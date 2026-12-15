#pragma once

#include <string>
#include <vector>

namespace probe {

// A USB device found on this machine.
struct UsbDevice {
    std::string vid;          // "0483"
    std::string pid;          // "3748"
    std::string manufacturer;
    std::string product;
    std::string serial;
    std::string bus;
    std::string address;
    std::string port;         // serial port of this device, e.g. /dev/ttyACM0; may be empty
};

// A programmer or serial adapter that can be used for flashing.
struct Programmer {
    std::string kind;   // stlink, jlink, cmsis-dap, usbasp, dfu, serial
    std::string name;   // human-readable name
    std::string vid_pid;// "0483:3748"
    std::string port;   // serial port, may be empty
    std::string serial; // USB serial number, may be empty
};

// Human-readable name of a known USB programmer or serial bridge, empty when unknown.
std::string usb_name(const std::string& vid, const std::string& pid);

// What the device is for: stlink, jlink, cmsis-dap, usbasp, dfu or serial.
// Empty when the device is not known.
std::string usb_kind(const std::string& vid, const std::string& pid);

// USB devices of this machine, from sysfs on Linux. Empty on platforms without a scanner.
std::vector<UsbDevice> usb_devices();

// Serial ports that exist now: /dev/ttyACM*, /dev/ttyUSB* on Linux.
std::vector<std::string> serial_ports();

// Programmers and serial adapters among the connected USB devices.
std::vector<Programmer> programmers();

} // namespace probe
