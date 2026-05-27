# Yucca C++ Style

This document narrows general systems C++ guidance into project-local rules.

## Design goals

Aim for all of these in every change; they are not ranked:

- correctness
- memory safety
- explicit ownership and lifetime
- API clarity
- testability
- performance
- ergonomic, conventional code

## Default choices

| Need | Prefer | Avoid |
|------|--------|-------|
| read-only string input | `std::string_view` | forcing callers to allocate |
| contiguous input | `std::span<const T>` | pointer-plus-length APIs |
| optional value | `std::optional<T>` | sentinel values |
| recoverable failure | `std::expected<T, E>` | `bool` plus out parameters |
| ownership | values or `std::unique_ptr<T>` | owning raw pointers |
| time | `std::chrono` types | naked integer units |
| polymorphism | concepts/templates | virtual dispatch by default |

## Performance discipline

Fast and efficient code is a project requirement, not a late optimization pass.

- keep hot-path data contiguous and cache-friendly by default
- use value semantics for small domain types and snapshots
- avoid hidden allocation, I/O, virtual dispatch, and synchronization in layout,
  focus, command application, and classification hot paths
- prefer concrete data structures with documented lookup complexity for runtime
  state, especially window identity and binding registries
- batch backend operations through placement/effect snapshots instead of issuing
  per-mutation Win32 calls from core code
- perform arithmetic that can cross API or user-input boundaries in a wider type
  or with explicit bounds checks; signed overflow is never acceptable
- prefer simple concrete types until measurement proves a more complex
  abstraction is necessary
- measure before making non-obvious performance claims
- document invariants when performance depends on ordering, triviality,
  coordinate units, or snapshot lifetime

## Naming

- namespaces, functions, methods, variables, and parameters use `lower_case`
- classes, structs, concepts, and enum types use `CamelCase`
- enum constants use `lower_case`
- private data members are prefixed with `m_`
- use complete English words unless a domain acronym is canonical (`DPI`,
  `IPC`, `HWND`, `Win32`)

## Ownership and lifetime

Required:

- use RAII for resources
- prefer automatic storage and value semantics
- pass smart pointers only when ownership is transferred or shared
- keep raw handles behind small typed platform wrappers and high-level domain
  abstractions
- guard empty views, invalid iterators, inactive handles, and moved-from
  ownership before dereference or pointer arithmetic

Forbidden by default:

- owning raw pointers
- `new`, `delete`, `malloc`, `free`
- `void*` in public interfaces
- unchecked pointer arithmetic
- Win32 handles in `modules/core`

## API and errors

- public headers must be self-contained
- prefer strong domain types over naked integers
- use `enum class` instead of integer flags
- use `std::expected<T, E>` for recoverable failures
- do not silently ignore unsupported commands or backend failures
- mark results `[[nodiscard]]` when ignoring them is probably a bug

## Documentation

Every public type and non-trivial public function needs a short purpose-first
comment. Include invariants, ownership, and thread-safety details when they
matter to callers.

Implementation comments should explain surprising constraints, especially
Win32 ordering, DPI, focus, hotkey, and privilege behavior.

