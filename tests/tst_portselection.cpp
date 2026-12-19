#include "PortSelection.h"

#include <string>
#include <vector>

struct Port {
    std::string portName, usbId;
    bool kenwoodAlias, isTs590;
};

int main()
{
    using ts590::selectSerialPort;
    const std::string old = "ttyUSB1", id = "cp2102:abc", empty;
    std::vector<Port> ports{{old, "", false, false}, {"ttyUSB0", id, false, true}};
    if (selectSerialPort(ports, id, old, false) != 1) return 1;
    if (selectSerialPort(ports, empty, old, true) != 1) return 2;
    if (selectSerialPort(ports, empty, old, false) != 0) return 3;
    ports.push_back({"ttyUSB2", "cp2102:def", true, true});
    if (selectSerialPort(ports, id, old, false) != 1) return 4;
    if (selectSerialPort(ports, empty, old, true) != 2) return 5;
    ports.erase(ports.begin() + 1);
    if (selectSerialPort(ports, id, old, false) != -1) return 6;
    ports = {{"ttyUSB0", id, false, true}, {old, id, false, true}};
    if (selectSerialPort(ports, id, old, false) != -1) return 7;
    if (selectSerialPort(ports, id, old, false, true) != 1) return 8;
    ports.clear();
    if (selectSerialPort(ports, id, old, false) != -1) return 9;
    return 0;
}
