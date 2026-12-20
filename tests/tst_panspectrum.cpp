#include "PanSpectrum.h"

int main() {
    using namespace pan;
    Spectrum fft;
    if (!fft.ready()) return 1;
    constexpr int view = 7025000, center = view + 320000;
    std::vector<uint8_t> iq(2 * pan::size);
    for (int delta : {-2000,0,2000}) {
        for (int i=0;i<pan::size;++i) {
            double phase = 2*std::numbers::pi*(view + delta - center)*i/rate;
            iq[2*i] = std::lround(128+64*std::cos(phase));
            iq[2*i+1] = std::lround(128+64*std::sin(phase));
        }
        auto frame = fft.transform(iq.data(),center);
        for (int span : {5000,10000,25000,50000,100000,200000,500000}) {
            auto values = frame.pixels(view,span,1000);
            if (values.size()!=1000) return 2;
            auto highest=std::max_element(values.begin(),values.end());
            if (std::abs(*highest+6.02)>0.1) return 3;
            double offset = ((highest-values.begin())-500)*span/1000.;
            if (std::abs(delta-offset)>binHz+span/1000.) return 4;
        }
        if (!frame.pixels(view+2000000,50000,1000).empty()) return 5;
    }
    if (!recapture(24999999,25000000) || recapture(center,view)) return 6;
    if (valid(0) || !valid(14025000) || valid(maximumHz+1) || valid(minimumHz-1)) return 7;
    for (int hz : {minimumHz,7025000,24999999,25000000,433920000,868300000,maximumHz}) {
        int capture = captureCenter(hz);
        if (!valid(capture) || recapture(capture,hz) || std::abs(capture-hz)!=320000) return 8;
    }
    return 0;
}
