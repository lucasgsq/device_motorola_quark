#pragma once
#include <map>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <chrono>

// Pointer identities only. This registry never reads a vendor object. Wrappers
// serialize native init/deinit; enqueue calls take a lease without that lock.
class QuarkAfLifetimeV64 {
    struct State {void* owner=nullptr;void* data=nullptr;unsigned active=0;bool closing=false,dead=false;};
    std::mutex lock_;std::condition_variable wake_;
    std::map<void*,std::shared_ptr<State>> owners_,data_;
    unsigned registered_=0,destroyed_=0,accepted_=0,rejected_=0,unknown_=0,timeouts_=0;
    void release(const std::shared_ptr<State>& s) {
        {std::lock_guard<std::mutex> guard(lock_);--s->active;}wake_.notify_all();
    }
public:
    struct Counts {unsigned registered,destroyed,accepted,rejected,unknown,inflight,timeouts;};
    class Lease {
        friend class QuarkAfLifetimeV64;
        QuarkAfLifetimeV64* owner_;std::shared_ptr<State> state_;
        Lease(QuarkAfLifetimeV64* owner,std::shared_ptr<State> state):owner_(owner),state_(state){}
    public:
        Lease(const Lease&)=delete;Lease& operator=(const Lease&)=delete;
        Lease(Lease&&)=default;
        explicit operator bool()const{return bool(state_);}
        ~Lease(){if(state_)owner_->release(state_);}
    };
    bool activate(void* owner,void* data) {
        std::lock_guard<std::mutex> guard(lock_);
        if(!owner || !data || (!owners_.count(owner)&&owners_.size()>=256) ||
                (!data_.count(data)&&data_.size()>=256))return false;
        auto old_owner=owners_.find(owner);auto old_data=data_.find(data);
        if((old_owner!=owners_.end()&&!old_owner->second->dead) ||
                (old_data!=data_.end()&&!old_data->second->dead))return false;
        auto state=std::make_shared<State>();state->owner=owner;state->data=data;
        owners_[owner]=state;data_[data]=state;++registered_;return true;
    }
    Lease acquire(void* data) {
        std::lock_guard<std::mutex> guard(lock_);auto found=data_.find(data);
        if(found==data_.end() || found->second->closing || found->second->dead) {
            ++rejected_;if(found==data_.end())++unknown_;return Lease(this,nullptr);
        }
        ++found->second->active;++accepted_;return Lease(this,found->second);
    }
    bool begin_destroy(void* owner,std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> guard(lock_);auto found=owners_.find(owner);
        if(found==owners_.end() || found->second->dead)return false;
        auto state=found->second;state->closing=true;
        if(!wake_.wait_for(guard,timeout,[&]{return state->active==0;})){++timeouts_;return false;}
        return true;
    }
    bool finish_destroy(void* owner) {
        std::lock_guard<std::mutex> guard(lock_);auto found=owners_.find(owner);
        if(found==owners_.end() || found->second->dead || !found->second->closing || found->second->active)return false;
        found->second->dead=true;++destroyed_;return true;
    }
    Counts counts() {
        std::lock_guard<std::mutex> guard(lock_);unsigned active=0;
        for(const auto& entry:owners_)active+=entry.second->active;
        return {registered_,destroyed_,accepted_,rejected_,unknown_,active,timeouts_};
    }
};
