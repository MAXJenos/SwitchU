#include "steamgriddb/ArtworkPixels.hpp"
#include <cassert>
#include <sstream>
#include <chrono>
#include <iostream>
int main() {
    namespace cache = switchu::artcache;
    for (int n : {1, 15, 16, 17, 32767, 32768, 32769, 1280*720}) {
        std::vector<std::uint8_t> src(4*n), dst;
        for (int i=0; i<4*n; ++i) src[i] = (i%4 == 3 ? 255 : i*37);
        for (int version : {2,1}) {
            assert(cache::opaque(src) == (version == 2));
            std::stringstream s;
            assert(cache::write(s, src, version == 2));
            auto data = s.str();
            assert(data.size() == n * (version==2 ? 3u : 4u));
            assert(cache::read(s,dst,version,data.size(),n) && dst == src);
            std::istringstream truncated(data.substr(1));
            assert(!cache::read(truncated,dst,version,data.size(),n) && dst.empty());
            assert(!cache::read(s,dst,version,data.size()+1,n));
            if(n==1280*720) {
                const auto start=std::chrono::steady_clock::now();
                for(int j=0;j<100;++j){s.clear(); s.seekg(0); assert(cache::read(s,dst,version,data.size(),n));}
                assert(src==dst);
                std::cout << "cache v" << version << " bytes=" << data.size() << " 100 RAM reads us=" << std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count() << std::endl;
            }
            src.back() = 254;
        }
    }
}
