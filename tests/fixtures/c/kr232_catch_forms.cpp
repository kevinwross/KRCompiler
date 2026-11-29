// Catch selection by reference and by const reference (ADR 0065 §Capability).
// Each form is exercised against a distinct thrown object so the status proves
// both matched and observed the right value. Returns 42.
//
// A by-value handler is rejected on every target today ("catch requires a
// reference to a class type") and is a separate all-target feature; it is not
// part of the M6 gate.
struct Error {
    int code;
};

static void throw_code(int code) {
    Error error;
    error.code = code;
    throw error;
}

int main() {
    // By reference: the handler names the thrown object.
    int by_reference = 0;
    try {
        throw_code(20);
    } catch (Error& error) {
        error.code += 1;
        by_reference = error.code;
    }
    if (by_reference != 21) {
        return 2;
    }

    // By const reference: the handler reads through a const binding.
    int by_const_reference = 0;
    try {
        throw_code(11);
    } catch (const Error& error) {
        by_const_reference = error.code;
    }
    if (by_const_reference != 11) {
        return 3;
    }

    return 42;
}
