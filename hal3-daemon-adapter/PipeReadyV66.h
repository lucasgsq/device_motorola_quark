#pragma once
#include <cstdint>
#include <cstddef>
// Caller holds requested_frames_mutex. Two distinct forward frames are needed
// from each processed path; duplicate CPP passes are not startup progress.
class QuarkPipeReadyV66 {
    struct Seen {uint32_t identity=0,sof=0,count=0;};Seen entries_[8]{};
public:
    void observe(uint32_t identity,uint32_t sof) {
        if(!(identity>>16) || !(identity&0xffff))return;
        Seen* empty=nullptr;
        for(auto& item:entries_) {
            if(item.identity==identity) {
                if(static_cast<int32_t>(sof-item.sof)>0){item.sof=sof;if(item.count<2)++item.count;}
                return;
            }
            if(!item.identity && !empty)empty=&item;
        }
        if(empty)*empty={identity,sof,1};
    }
    unsigned samples(uint32_t session,uint32_t stream)const {
        if(!session || session>0xffff || !stream || stream>0xffff)return 0;
        const uint32_t id=(session<<16)|stream;
        for(const auto& item:entries_)if(item.identity==id)return item.count;
        return 0;
    }
    bool ready(uint32_t session,uint32_t first,uint32_t second)const {
        return first!=second && samples(session,first)>=2 && samples(session,second)>=2;
    }
    bool reset(uint32_t session) {
        bool changed=false;for(auto& item:entries_)if(item.identity && item.identity>>16==session){item={};changed=true;}return changed;
    }
};
