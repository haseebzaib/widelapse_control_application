#include "cameraController/cameraController.hpp"
#include "sftpController/sftpController.hpp"
#include "schedulingController/schedulingController.hpp"
#include "cloudController/mqttController.hpp"
#include "cloudController/mqttRemoteCommand.hpp"
#include "utils/diagnostic.hpp"
#include "utils/utils.hpp"
#include "main.hpp"
#include <chrono>
#include <ctime>
#include <filesystem>
#include <format>
#include <iostream>
#include <mutex>
#include <string>

diagnostic::systemDiagnostic systemInfo;
std::mutex cameraMutex;
const std::filesystem::path imageDirectory = "/opt/widelapse/images";

static std::string get_image_name_with_timestamp();
static void capture();
static void transfer();

static std::string get_image_name_with_timestamp()
{
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm localTime{};
    localtime_r(&time, &localTime);
    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  now.time_since_epoch())
                                  .count() %
                              1000;

    return std::format("image_{:04}-{:02}-{:02}_{:02}-{:02}-{:02}_{:03}.jpg",
                       localTime.tm_year + 1900, localTime.tm_mon + 1,
                       localTime.tm_mday, localTime.tm_hour,
                       localTime.tm_min, localTime.tm_sec, milliseconds);
}

static void capture()
{
    std::lock_guard lock(cameraMutex);
    const auto imagePath = imageDirectory / get_image_name_with_timestamp();
    // Publish the .jpg only after capture finishes so transfer cannot read it early.
    const std::filesystem::path temporaryPath = imagePath.string() + ".part";
    if (mainCamera.capture_image(temporaryPath))
    {
        std::filesystem::rename(temporaryPath, imagePath);
        std::cout << "Image saved: " << imagePath << '\n';
        /** we transfer anyways still in camera capture at the same time */
        transfer();
    }
    else
    {
        std::filesystem::remove(temporaryPath);
        std::cout << "Capture failed\n";
    }
}

static void transfer()
{
    if (!mainSftpServer.is_connected() && !mainSftpServer.connect_sftp())
    {
        std::cout << "SFTP connection failed; retrying next transfer interval\n";
        return;
    }
    mainSftpServer.transfer_pending_images(imageDirectory);
}

#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc >= 2 && std::string_view(argv[1]) == "vpn")
    {
        execv("/usr/local/bin/widelapse-vpn", argv + 1);
        perror("widelapse-vpn");
        return 1;
    }

    using namespace std::chrono;

    std::filesystem::create_directories(imageDirectory);

    const auto saved = utils::read_json("/opt/widelapse/configs/sftp_information.json");
    if (!saved.is_null())
    {

        std::string addr_ = saved.at("serverAddr").get<std::string>();
        int port_ = saved.at("port").get<int>();
        std::string username_ = saved.at("username").get<std::string>();
        std::string password_ = saved.at("password").get<std::string>();
        std::string remoteDirectoryPath_ = saved.at("remoteDirectoryPath").get<std::string>();

        if (addr_.empty() || port_ <= 0 || port_ > 65535 ||
            username_.empty() || password_.empty() || remoteDirectoryPath_.empty())
        {
            throw std::invalid_argument("one or more fields are empty inside the payload");
        }

        mainSftpServer.update_server_info(addr_, port_, username_, password_, remoteDirectoryPath_);
    }
    else
    {
        std::cout << "no sftp server file saved so using default credentials\n";

        mainSftpServer.update_server_info("94.130.57.90", 22, "sftpuser", "P@ssword.com@2k25*", "/media/newc2ae86228-projcde50db9-came935a3401");
    }

    // Declared last: both workers stop before their captured resources are destroyed.
    schedulingController cameraScheduler("cameraScheduler");
    schedulingController transferScheduler("transferScheduler");

    cloudController::mqttRemoteCommand::init_scheduling(
        cameraScheduler, transferScheduler, capture, transfer);

    // Stop MQTT before destroying schedulers referenced by the command handler.
    struct mqttLifetime
    {
        mqttLifetime() { cloudController::mqttController::init(); }
        ~mqttLifetime() { cloudController::mqttController::stop(); }
    } mqtt;

    std::cout << "Schedules running. Commands: capture, summary, exit\n";
    std::string command;
    while (std::getline(std::cin, command))
    {
        if (command == "capture")
        {
            capture();
        }
        else if (command == "summary")
        {
            std::lock_guard lock(cameraMutex);
            if (mainCamera.connect())
                std::cout << mainCamera.get_summary() << '\n';
        }
        else if (command == "exit")
        {
            break;
        }
        else if (command == "systeminfo")
        {
            diagnostic::get_info(systemInfo);
        }
    }
    return 0;
}
