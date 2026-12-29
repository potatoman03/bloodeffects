#pragma once
#include <SPBasic.h>
#include <algorithm>
#include <string>

namespace blood {
struct MissingSuite { const char* name; };
template<class T> class Suite {
    SPBasicSuite* basic;
    const char* name;
    int version;
    const T* table;
public:
    Suite(SPBasicSuite* b, const char* n, int v):basic(b),name(n),version(v),table(nullptr) {
        const void* handle=nullptr;
        if(!basic || !basic->AcquireSuite || !basic->ReleaseSuite ||
           basic->AcquireSuite(name,version,&handle) || !handle) throw MissingSuite{n};
        table=static_cast<const T*>(handle);
    }
    Suite(const Suite&)=delete;
    Suite& operator=(const Suite&)=delete;
    ~Suite(){basic->ReleaseSuite(name,version);}
    const T* operator->() const {return table;}
};
template<class T,size_t N> void chars(T (&dst)[N],const std::string& text){
    size_t i=0;
    for(;i<std::min(text.size(),N-1);i++) dst[i]=T(static_cast<unsigned char>(text[i]));
    dst[i]=0;
}
}
