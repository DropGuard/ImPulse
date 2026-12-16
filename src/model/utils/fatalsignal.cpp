#include "fatalsignal.h"

#include <QtGlobal>

#if defined(Q_OS_LINUX)
#include <QByteArray>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <initializer_list>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
#endif

namespace {
#if defined(Q_OS_LINUX)
int gLogFd = -1;
volatile std::sig_atomic_t gHandling = 0;

const char *signalName(int signal) noexcept {
    switch(signal) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    default: return "SIGUNKNOWN";
    }
}

char *appendText(char *out, const char *text) noexcept {
    while(*text)
        *out++ = *text++;
    return out;
}

char *appendUnsigned(char *out, unsigned long long value, unsigned base) noexcept {
    char digits[24];
    char *cursor = digits;
    do {
        const unsigned digit = static_cast<unsigned>(value % base);
        *cursor++ = static_cast<char>(digit < 10 ? '0' + digit : 'a' + digit - 10);
        value /= base;
    } while(value != 0);
    while(cursor != digits)
        *out++ = *--cursor;
    return out;
}

char *appendNumber(char *out, long long value) noexcept {
    if(value < 0) {
        *out++ = '-';
        return appendUnsigned(out, static_cast<unsigned long long>(-(value + 1)) + 1, 10);
    }
    return appendUnsigned(out, static_cast<unsigned long long>(value), 10);
}

char *appendPointer(char *out, unsigned long long value) noexcept {
    *out++ = '0';
    *out++ = 'x';
    return appendUnsigned(out, value, 16);
}

unsigned long long instructionPointer(void *raw) noexcept {
    if(!raw)
        return 0;
#if defined(__x86_64__)
    const auto *context = static_cast<const ucontext_t *>(raw);
    return static_cast<unsigned long long>(context->uc_mcontext.gregs[REG_RIP]);
#elif defined(__aarch64__)
    const auto *context = static_cast<const ucontext_t *>(raw);
    return static_cast<unsigned long long>(context->uc_mcontext.pc);
#else
    return 0;
#endif
}

void writeAll(int fd, const char *data, std::size_t size) noexcept {
    while(size != 0) {
        const ssize_t written = ::write(fd, data, size);
        if(written <= 0)
            return;
        data += written;
        size -= static_cast<std::size_t>(written);
    }
}

void fatalSignal(int signal, siginfo_t *info, void *context) noexcept {
    if(gHandling) {
        ::_exit(128 + signal);
    }
    gHandling = 1;
    if(gLogFd >= 0) {
        char buffer[256];
        char *cursor = buffer;
        cursor = appendText(cursor, "\n--- impulse fatal signal ");
        cursor = appendText(cursor, signalName(signal));
        cursor = appendText(cursor, "(");
        cursor = appendNumber(cursor, signal);
        cursor = appendText(cursor, ") code=");
        cursor = appendNumber(cursor, info ? info->si_code : 0);
        cursor = appendText(cursor, " addr=");
        cursor = appendPointer(cursor, reinterpret_cast<std::uintptr_t>(info ? info->si_addr : nullptr));
        cursor = appendText(cursor, " pc=");
        cursor = appendPointer(cursor, instructionPointer(context));
        cursor = appendText(cursor, " tid=");
        cursor = appendNumber(cursor, static_cast<long long>(::syscall(SYS_gettid)));
        cursor = appendText(cursor, " ---\n");
        writeAll(gLogFd, buffer, static_cast<std::size_t>(cursor - buffer));
    }
    // SA_RESETHAND restored the default disposition on entry. A hardware
    // fault refaults on return and dumps the original context; a signal sent
    // by raise/kill needs to be queued once more because returning would
    // merely resume the interrupted thread.
    if(!info || info->si_code <= 0)
        ::kill(::getpid(), signal);
}
#endif
} // namespace

bool FatalSignal::install(const QString &logPath) {
#if defined(Q_OS_LINUX)
    const QByteArray encoded = logPath.toUtf8();
    const int fd = ::open(encoded.constData(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if(fd < 0)
        return false;
    bool installed = false;
    bool ok = true;
    for(const int signal : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) {
        struct sigaction current{};
        if(::sigaction(signal, nullptr, &current) != 0) {
            ok = false;
            continue;
        }
        if(current.sa_handler != SIG_DFL)
            continue; // Another runtime (sanitizer, crash reporter) owns this signal.
        struct sigaction action{};
        action.sa_sigaction = &fatalSignal;
        ::sigemptyset(&action.sa_mask);
        action.sa_flags = SA_SIGINFO | SA_RESETHAND;
        if(::sigaction(signal, &action, nullptr) != 0) {
            ok = false;
            continue;
        }
        installed = true;
    }
    if(!installed) {
        ::close(fd);
        return ok;
    }
    gLogFd = fd;
    return ok;
#else
    Q_UNUSED(logPath);
    return true;
#endif
}
