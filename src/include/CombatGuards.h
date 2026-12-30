#pragma once
#include <utility>

namespace combat {
template<class Actor>
class ActorPin {
    using Handle=decltype(std::declval<Actor&>().GetHandle());
    Handle handle;
    decltype(std::declval<Handle>().get()) pinned;
    Actor* original;
public:
    explicit ActorPin(Actor* actor) : handle(actor->GetHandle()),pinned(handle.get()),original(actor) {}
    bool current() const {
        return pinned.get()==original && handle.get().get()==original &&
            !original->IsDeleted() && !original->IsDisabled() && original->Is3DLoaded();
    }
};

// Read both graph flags on every contact. The dodge mod owns their lifetime.
template<class Actor>
bool inIFrame(Actor* actor)
{
    bool enabled=false, active=false;
    return actor && actor->GetGraphVariableBool("bIframeActive",enabled) && enabled &&
        actor->GetGraphVariableBool("bInIframe",active) && active;
}

// Precision and vanilla can call each other synchronously. Keep unrelated pairs independent.
struct MeleeContact {
    inline static thread_local MeleeContact* top{};
    MeleeContact* previous{top};
    const void* attacker;
    const void* target;
    bool duplicate{};
    MeleeContact(const void* a,const void* b) : attacker(a),target(b) {
        for (auto p=previous;p;p=p->previous)
            if (p->attacker==a && p->target==b) { duplicate=true; break; }
        top=this;
    }
    MeleeContact(const MeleeContact&)=delete;
    ~MeleeContact() { top=previous; }
};
}
