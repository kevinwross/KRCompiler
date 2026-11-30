// A call through a function pointer is enforced only when the compiler can
// prove the target. This fixture pins the two documented limits (ADR 0068's
// dated amendment): a genuinely dynamic target is not terminated, because its
// exception specification is unknown at the call site, and a statically known
// target that is not declared `noexcept` keeps its potentially-throwing
// contract. Both exceptions must reach the handlers and be caught.
//
// Returns 42 only if all three calls were caught with the right code; a
// compiler that terminates a call here exits 134.

struct Error {
    int code;
};

void refuses() noexcept {
    Error error;
    error.code = 1;
    throw error;
}

void accepts() {
    Error error;
    error.code = 2;
    throw error;
}

typedef void (*Hook)();

// The selected pointer is not known at the call site, even though every value
// it can take is known here.
Hook pick(Hook first, Hook second, int which) {
    return which ? first : second;
}

int main() {
    int status = 0;

    Hook dynamic = pick(refuses, accepts, 1);
    try {
        dynamic();
    } catch (Error &error) {
        if (error.code != 1) {
            status = 1;
        }
    }

    Hook stored = accepts;
    try {
        stored();
    } catch (Error &error) {
        if (error.code != 2) {
            status = 2;
        }
    }

    // Statically known, but not declared noexcept: the call is legal and the
    // exception propagates.
    try {
        ((Hook)accepts)();
    } catch (Error &error) {
        if (error.code != 2) {
            status = 3;
        }
    }

    return status == 0 ? 42 : status;
}
