#include <ludus/foundation/base/core.h>

#include <cerrno>
#include <emscripten/wasm_worker.h>
#include <pthread.h>

// std::mutex for the audio package's Wasm Workers build. libc++ implements
// std::mutex with these four functions, and Emscripten links no pthread API into
// a Wasm Workers program (ChangeLog 5.0.3 and 5.0.4). Earlier SDKs linked stubs
// that returned success without locking, so Foundation's shared state (memory
// observation, logging, string tables) was unguarded between the owner page and
// the decoder worker.
//
// Thanks to the Emscripten authors, wasm_worker.h and threading_primitives.h, for
// the lock. wasm_worker.h declares it in 4.0.23 as well as in 7.0.5. It
// spins: the page and the AudioWorklet may not block in Atomics.wait(), and every
// guarded section is short. The render callback takes no lock.
// https://github.com/emscripten-core/emscripten/blob/7.0.5/system/include/emscripten/threading_primitives.h

namespace
{
using ludus::foundation::uint32;

static_assert(sizeof(pthread_mutex_t) >= sizeof(uint32) && alignof(pthread_mutex_t) >= alignof(uint32));

// A mutex is all zero when unlocked, whether constant-initialized or destroyed;
// its first word is the Emscripten lock.
emscripten_lock_t* GetLock(pthread_mutex_t* mutex) noexcept
{
    return reinterpret_cast<emscripten_lock_t*>(mutex);
}
} // namespace

extern "C" {
int pthread_mutex_lock(pthread_mutex_t* mutex)
{
    emscripten_lock_busyspin_waitinf_acquire(GetLock(mutex));
    return 0;
}

int pthread_mutex_trylock(pthread_mutex_t* mutex)
{
    return emscripten_lock_try_acquire(GetLock(mutex)) == true ? 0 : EBUSY;
}

int pthread_mutex_unlock(pthread_mutex_t* mutex)
{
    emscripten_lock_release(GetLock(mutex));
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t*)
{
    return 0;
}
}
