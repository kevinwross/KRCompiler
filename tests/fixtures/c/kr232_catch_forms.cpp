// Catch selection by reference, by const reference and by value (ADR 0065
// §Capability, ADR 0026 §Landing pads). Each form is exercised against a
// distinct thrown object so the status proves both matched and observed the
// right value. A by-value handler copy-initialises its parameter from the
// exception object: the class's copy constructor runs, the handler's copy is
// destroyed when the handler leaves, and a polymorphic exception is sliced to
// the handler's static type. Returns 42.

struct Error {
    int code;
};

struct Pair {
    int first;
    int second;
};

static void throw_code(int code) {
    Error error;
    error.code = code;
    throw error;
}

static int copied = 0;
static int destroyed = 0;

struct Tracked {
    int value;
    Tracked() { value = 0; }
    Tracked(const Tracked& other) {
        copied = copied + 1;
        value = other.value;
    }
    ~Tracked() { destroyed = destroyed + 1; }
};

static void throw_tracked(int value) {
    Tracked tracked;
    tracked.value = value;
    throw tracked;
}

static int logged = 0;

struct Logged {
    int value;
    ~Logged() { logged = logged + 1; }
};

struct Base {
    virtual int kind() const { return 1; }
    int code;
};

struct Derived : Base {
    int kind() const override { return 2; }
};

static void throw_derived(int code) {
    Derived derived;
    derived.code = code;
    throw derived;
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

    // By value: the handler named `error` is a copy, so mutating it leaves the
    // thrown object alone and the value crossed the copy.
    int by_value = 0;
    try {
        throw_code(30);
    } catch (Error error) {
        error.code += 1;
        by_value = error.code;
    }
    if (by_value != 31) {
        return 4;
    }

    // A by-value handler copy-initialises through the class's copy constructor,
    // and its copy is destroyed when the handler exits. throw_tracked's own
    // local is destroyed while the exception propagates, and the exception
    // object itself is destroyed when the handler exits, so three destructor
    // calls are expected: the thrown local, the handler copy and the exception
    // object.
    copied = 0;
    destroyed = 0;
    int tracked_value = 0;
    try {
        throw_tracked(41);
    } catch (Tracked tracked) {
        tracked_value = tracked.value;
    }
    if (tracked_value != 41) {
        return 5;
    }
    if (copied != 1) {
        return 6;
    }
    if (destroyed != 3) {
        return 7;
    }

    // A throw from inside the handler destroys the handler's copy on the way
    // out, before the enclosing handler sees the new exception. The old
    // exception object's destructor is not yet called on this path: leaving a
    // handler by throwing a different exception still skips `__cxa_end_catch`,
    // a pre-existing limitation recorded in ADR 0065's errata.
    copied = 0;
    destroyed = 0;
    int escaped = 0;
    try {
        try {
            throw_tracked(61);
        } catch (Tracked tracked) {
            (void)tracked.value;
            throw_code(7);
        }
    } catch (Error& error) {
        escaped = error.code;
    }
    if (escaped != 7) {
        return 8;
    }
    if (copied != 1) {
        return 9;
    }
    if (destroyed != 2) {
        return 10;
    }

    // A by-value handler of a base class slices the thrown derived object to
    // the handler's static type: the copy's vtable is Base's, so a virtual call
    // through a reference to the copy reaches Base::kind (1), not
    // Derived::kind (2). The data member still crossed the copy.
    int sliced_kind = 0;
    int sliced_code = 0;
    try {
        throw_derived(9);
    } catch (Base base) {
        Base& sliced = base;
        sliced_kind = sliced.kind();
        sliced_code = base.code;
    }
    if (sliced_code != 9) {
        return 11;
    }
    if (sliced_kind != 1) {
        return 12;
    }

    // The unnamed by-value form `catch (T)` is a handler: it selects the same
    // type and runs its body without a name to bind.
    int unnamed = 0;
    try {
        throw_code(13);
    } catch (Error) {
        unnamed = 1;
    }
    if (unnamed != 1) {
        return 13;
    }

    // A rethrow leaves the handler the same way a new throw does: the handler's
    // copy is destroyed while the same exception propagates outward. The outer
    // handler exits normally, so the exception object is destroyed there too:
    // local, handler copy and exception object are three destructor calls.
    copied = 0;
    destroyed = 0;
    int rethrown = 0;
    try {
        try {
            throw_tracked(81);
        } catch (Tracked tracked) {
            rethrown = tracked.value;
            throw;
        }
    } catch (Tracked& error) {
        rethrown = rethrown + error.value;
    }
    if (rethrown != 162) {
        return 18;
    }
    if (copied != 1) {
        return 19;
    }
    if (destroyed != 3) {
        return 20;
    }

    // A throw that leaves the handler runs the destructors of the objects the
    // handler body constructed, and the handler's copy is destroyed last. The
    // body-local destructible has no constructor call, so the copy's cleanup
    // pad is only entered through the body object's pad. As above, the old
    // exception object's destructor is skipped on this pre-existing path.
    copied = 0;
    destroyed = 0;
    logged = 0;
    escaped = 0;
    try {
        try {
            throw_tracked(71);
        } catch (Tracked tracked) {
            Logged object;
            object.value = tracked.value;
            throw_code(17);
        }
    } catch (Error& error) {
        escaped = error.code;
    }
    if (escaped != 17) {
        return 21;
    }
    if (logged != 1) {
        return 22;
    }
    if (copied != 1) {
        return 23;
    }
    if (destroyed != 2) {
        return 24;
    }

    // A trivial record may copy field by field: every member crosses the copy.
    int pair_sum = 0;
    try {
        Pair pair;
        pair.first = 3;
        pair.second = 4;
        throw pair;
    } catch (Pair copy) {
        pair_sum = copy.first + copy.second;
    }
    if (pair_sum != 7) {
        return 25;
    }

    return 42;
}
