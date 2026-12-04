#include <iostream>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#include "SMS_STS.h"

int main(int argc, char* argv[])
{
    const char* port = argc > 1 ? argv[1] : "/dev/serusb1";

    const bool move =
        argc > 2 && std::strcmp(argv[2], "--move") == 0;

    constexpr int BAUDRATE = 1000000;
    constexpr int MOTOR_ID = 5;
    constexpr int OFFSET = 100;
    constexpr int SPEED = 200;
    constexpr int ACCELERATION = 10;

    SMS_STS servo;

    // Open serial connection
    if (!servo.begin(BAUDRATE, port)) {
        std::cerr << "Failed to open " << port << std::endl;
        return 1;
    }

    std::cout << "Connected to " << port << std::endl;

    auto fail = [&](const char* message) {
        std::cerr << message << std::endl;
        servo.end();
        return 1;
    };

    // Ping all six motors
    bool allConnected = true;

    for (int id = 1; id <= 6; ++id) {
        bool connected = servo.Ping(id) == id;

        std::cout << "Motor " << id << ": "
                  << (connected ? "OK" : "FAILED")
                  << std::endl;

        allConnected &= connected;
    }

    if (!allConnected) {
        return fail("Motor communication test failed");
    }

    // Read current wrist roll position
    int initial = servo.ReadPos(MOTOR_ID);

    if (initial < 0 || initial > 4095) {
        return fail("Failed to read motor position");
    }

    std::cout << "Initial position: " << initial << std::endl;

    // Read-only test unless --move is specified
    if (!move) {
        std::cout << "Communication test successful."
                  << std::endl;
        servo.end();
        return 0;
    }

    // Ensure the motor is in position control mode
    if (servo.readByte(MOTOR_ID, SMS_STS_MODE) != 0) {
        return fail("Motor is not in position control mode");
    }

    // Read configured motor position limits
    int minPos = servo.readWord(
        MOTOR_ID, SMS_STS_MIN_ANGLE_LIMIT_L);

    int maxPos = servo.readWord(
        MOTOR_ID, SMS_STS_MAX_ANGLE_LIMIT_L);

    if (minPos < 0 || maxPos > 4095 ||
        minPos >= maxPos ||
        initial < minPos || initial > maxPos) {
        return fail("Invalid motor position limits");
    }

    int target = initial + OFFSET;

    if (target > maxPos) {
        target = initial - OFFSET;
    }

    if (target < minPos || target > maxPos) {
        return fail("Target position outside motor limits");
    }

    // Set the initial goal before enabling torque
    if (servo.WritePosEx(MOTOR_ID, initial,
                         SPEED, ACCELERATION) != 1) {
        return fail("Failed to set initial goal");
    }

    if (servo.EnableTorque(MOTOR_ID, 1) != 1) {
        return fail("Failed to enable torque");
    }

    // Move wrist roll motor
    std::cout << "Moving to: " << target << std::endl;

    if (servo.WritePosEx(MOTOR_ID, target,
                         SPEED, ACCELERATION) != 1) {
        return fail("Movement command failed");
    }

    sleep(2);

    int actual = servo.ReadPos(MOTOR_ID);

    std::cout << "Actual position: " << actual << std::endl;

    if (actual < 0 || actual > 4095 ||
        std::abs(actual - target) > 20) {
        return fail("Motor did not reach target position");
    }

    // Return to original position
    std::cout << "Returning to: " << initial << std::endl;

    if (servo.WritePosEx(MOTOR_ID, initial,
                         SPEED, ACCELERATION) != 1) {
        return fail("Return command failed");
    }

    sleep(2);

    int finalPos = servo.ReadPos(MOTOR_ID);

    std::cout << "Final position: " << finalPos << std::endl;

    if (finalPos < 0 || finalPos > 4095 ||
        std::abs(finalPos - initial) > 20) {
        return fail("Motor did not return to initial position");
    }

    servo.end();

    std::cout << "Movement test completed successfully."
              << std::endl;

    return 0;
}