# C++ standard-library subset

**Status:** current state, 2026-11-30. This document defines exactly what
`sysroot/include` ships and what a program can call. It is the reference the
user manual's standard-library section points at; the plan owns the library
ladder (`D-021`), and this document records the subset that ladder has delivered
so far.

The subset is freestanding: there is no allocator model, no `initializer_list`,
no locale, and no iostream. Containers allocate with `malloc` from the target
runtime, and the element types must satisfy the requirements stated per header
below.

## What ships

| Header | Provides |
|---|---|
| `<array>` | `array<T, N>`: construction, `operator[]`, `at`, `front`, `back`, `data`, `size`, `empty`, `fill`, `begin`/`end`, `==`, `!=` |
| `<exception>` | `exception` with the virtual destructor and `what()` |
| `<functional>` | fourteen function objects: `less`, `greater`, `less_equal`, `greater_equal`, `equal_to`, `not_equal_to`, `plus`, `minus`, `multiplies`, `divides`, `logical_and`, `logical_or`, `logical_not`, `negate` |
| `<memory>` | `unique_ptr<T>`: move construction and assignment, deleted copy, destructor, `operator*`, `operator->`, `get`, `release`, `reset(pointer = 0)`, `swap`, `explicit operator bool`; `make_unique<T>(args...)` |
| `<stdexcept>` | `logic_error`, `runtime_error`, `out_of_range`, `invalid_argument`, `length_error`, `overflow_error`, each built from a message |
| `<string>` | heap-owned byte sequence: default, `const char*`, copy and move construction; copy and move assignment (the `const char*` assignment is unreachable — see below); `c_str`, `data`, `size`, `length`, `empty`, `operator[]`, `clear`, `reserve`; `append(const char*)`; `operator+=(const char*)`; free `==`, `!=`, `+` |
| `<tuple>` | `tuple<Ts...>` and `tuple<>` with named access (`.head`/`.tail`, `tuple_size`, `tuple_head`, `tuple_tail`) and `make_tuple` |
| `<typeinfo>` | `type_info` with `name`, `raw_name`, `operator==`, `operator!=`, `before`, `hash_code`, and `bad_cast` |
| `<utility>` | `move`, `swap` |
| `<vector>` | `vector<T>`: default, copy and move construction; copy and move assignment; `size`, `capacity`, `empty`, `operator[]`, `front`, `back`, `data`, `begin`, `end`, `clear`, `reserve`, `push_back`, `pop_back`, `insert(position, value)`, `erase(position)`, `erase(first, last)` |

## What shapes the headers

Two front-end limits decide the shape of these headers, and a change to either
would let the headers move closer to the standard:

1. **A member function is selected by name and constness, not by argument count
   or type.** Two members of one name with different arities can be declared but
   a call cannot select between them (`wrong number of arguments to function
   call`), and a same-arity pair resolves to whichever was declared first.
   Every shipped header therefore declares at most one signature per member
   name; where the standard has several forms, the header either takes a
   defaulted parameter (as `vector::erase` does) or omits the form.
2. **A class-template typedef does not resolve as a member declaration's type**,
   so `iterator`/`const_iterator`/`size_type` typedefs are absent and `begin()`
   / `end()` return `T*`/`const T*`. A class template's constructor overloads do
   work, and default arguments do work.

Free functions are likewise keyed by bare name, so a function or function
template is never overloaded; `tuple_head` and `tuple_tail` are separate names
rather than `get<I>`. Placement new, variadic templates, move construction and
assignment, and a user-declared assignment operator are in place.

## The vector element model

`vector<T>` keeps contiguous storage from `malloc` and constructs each element
with placement new. Following the rest of the header:

- `T` must be default-constructible and copy-assignable. Growth constructs the
  new block's elements with the default constructor and assigns the old values
  into them; it does not copy-construct, so a type that is copy-constructible
  but not default-constructible does not work here.
- An element's own copy assignment runs for every shift, growth and insert, so a
  type that owns a resource (another `std::string`, for example) moves that
  resource correctly rather than being field-copied.
- There is no allocator parameter; storage always comes from and goes to
  `malloc`/`free`, and `__krc_destroy` runs the element's destructor.
- An operation invalidates iterators, pointers and references to elements it
  moves or destroys, exactly as the standard allows for a reallocation.

## The vector insertion/removal slice

`insert(position, value)` inserts one element before `position`, shifting the
elements at and after it one place right by assignment and growing the storage
with `reserve` when `size() == capacity()`. It returns the inserted element's
position. The parameter is a by-value copy, so inserting a copy of an element of
the same vector is safe even when the insert reallocates.

`erase(position)` removes one element; `erase(first, last)` removes the half-open
range. Both shift the survivors left by assignment and destroy each removed
element exactly once, and both return the position of the element that followed
the removed ones (`end()` when the last element is removed). An empty range is a
no-op. The range form is one declaration with a defaulted second parameter
because of the member-overload limit above; the call syntax is the standard one.

The forms of `insert`/`erase` that are **not** provided are the fill form
`insert(position, count, value)` and the range form
`insert(position, first, last)`: both have a different argument count from the
single-value form, so they cannot share its name. A program that needs them
builds the result with repeated `insert`/`push_back` for now.

## Declared but not reachable

The `<string>` header declares four forms that cannot be reached. This is
recorded rather than fixed here so the subset statement stays truthful:

| Declaration | What happens |
|---|---|
| `string::append(const char* text, size_t count)` | `error: wrong number of arguments to function call` — the single-argument `append` is selected |
| `string::append(const string& other)` | `error: IR verifier: function 'main': call argument type mismatch` — the `const char*` overload is selected |
| `string::operator+=(const string& other)` | `error: IR verifier: function 'main': call argument type mismatch` — the `const char*` overload is selected |

`string::operator=(const char*)` is the fourth unreachable declaration. The
assignment path selects the copy or move assignment operator, not an operator
taking a non-record parameter, so `a = "literal"` fails with `expression is not
an lvalue` and then `store type does not match its pointer`. `a = std::string(...)`,
`a = other_string` and `a = std::move(other)` work; the move assignment is
selected for an rvalue operand and empties the source, as it does for `vector`. A
fix is an API decision (re-shape the header to one signature per name) or a
front-end change that resolves a member by its argument list; either lands with
its own tests.

No other shipped header has an unreachable declaration. The const overload pairs
in `<array>`, `<vector>` and `<string>` are reachable because constness is part
of the member selection; constructors are selected by their argument list, so
the `tuple` constructors work; and no other header declares two
non-constructor members of one name.

## Not in the subset

- `<iostream>`, `<sstream>`, `<iomanip>`: v1.3 in the plan; `printf` is the
  formatted-output path.
- `<algorithm>`, `<map>`, `<unordered_map>`, `<deque>`, `<list>`; the C++17
  library (`optional`, `variant`, `any`, `string_view`, `byte`, `apply`,
  `invoke`); filesystem and parallelism; `initializer_list`.
- `vector`: `at`, `resize`, `emplace_back`, fill and range `insert`,
  `iterator`/`const_iterator`/`size_type` typedefs, the count and range
  constructors, and `operator==`/`operator<`.
- `string`: `push_back`, `pop_back`, `find`/`rfind`, `substr`, `compare`,
  `insert`/`erase`, the relational operators other than `==`/`!=`, and the four
  forms recorded above.
- `tuple`: `get<I>`, `tuple_cat`, `tie`, `apply` (member-function templates and
  function-template overloads are absent).

## Target notes

- `array::at` throws `out_of_range` on KR32, KR216 and KR232; on KR16 it calls
  `abort()` instead because that profile has no exceptions.
- `vector` and `string` allocate through the runtime's `malloc`, which every
  target's runtime provides; the KR232 link needs `libc_full.c` for it.
- `vector` and `string` themselves do not throw. The insert/erase fixture also
  compiles and exits 42 on KR16; it is registered as a row on KR32 and KR232.
