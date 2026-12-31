// Kernel objects that have a name (a pipe, a desktop, an event): the name, when it must not be
// guessable, and who may open them.
#pragma once

#include "core/common.h"

namespace tw {

// 128 random bits as 32 hex digits, from Windows' random number generator, for a name that no other
// program can have taken beforehand. It is a secret only until the object exists: Windows lists the
// names of pipes, desktops and events to whoever asks, and who may then open the object is for its
// security to say. Empty when Windows cannot provide random numbers: do without the object then,
// there is no second-best name.
std::wstring randomName();

// Who may open an object, beside the system and administrators, who always may.
enum class Admit : u8 {
    User,   // the user this process runs as: any of that user's programs, elevated or not
    // nobody else. Not even this user's own unelevated programs: the owner's standing right to
    // change who may is taken away, too
    Administrators,
};

// The security for such an object, made for CreateNamedPipe, CreateEvent and the like. With `sealed`
// and administrator rights, processes of lower integrity may read the object but not change it.
//
// Ask valid() before making an object that has to be protected: without a descriptor get() is null,
// which Windows takes to mean its default security, not none.
class ObjectSecurity {
public:
    explicit ObjectSecurity(bool sealed = false) : ObjectSecurity(Admit::User, sealed) {}
    explicit ObjectSecurity(Admit who, bool sealed = false);
    ~ObjectSecurity();
    ObjectSecurity(const ObjectSecurity&) = delete;
    ObjectSecurity& operator=(const ObjectSecurity&) = delete;
    bool valid() const { return descriptor_ != nullptr; }
    SECURITY_ATTRIBUTES* get() { return descriptor_ ? &attributes_ : nullptr; }

private:
    SECURITY_ATTRIBUTES attributes_{};
    void* descriptor_ = nullptr;
};

}   // namespace tw
