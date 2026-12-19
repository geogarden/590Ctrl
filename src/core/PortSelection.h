#pragma once

namespace ts590 {

// A remembered USB device may have moved. Never fall back to a reused
// tty number when its identity is missing or ambiguous.
template<class Ports, class String>
int selectSerialPort(const Ports &ports, const String &id, const String &name, bool legacy, bool manual = false)
{
    int match = -1, count = 0, named = -1, radio = -1, radios = 0;
    for (int i = 0; i < int(ports.size()); ++i) {
        const auto &p = ports[i];
        if (id.size()) {
            if (p.usbId != id)
                continue;
            ++count;
            match = i;
        }
        if (p.kenwoodAlias && (id.size() || legacy || !name.size()))
            return i;
        if (p.portName == name)
            named = i;
        if (p.isTs590) {
            radio = i;
            ++radios;
        }
    }
    if (id.size())
        return count == 1 ? match : (manual ? named : -1);
    if (legacy && radios == 1)
        return radio;
    if (named >= 0)
        return named;
    return name.size() || radios != 1 ? -1 : radio;
}

} // namespace ts590
