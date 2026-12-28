# Design: Messages for the Editor Sandbox

**Status:** In Progress. The message codec, its tests and its fuzzer are in place in
`donner/base/ipc`. No process uses them yet; the first protocol, the child process and its
operating system restrictions remain.
**Author:** Claude Opus 5.6
**Requested by:** Jeff McGlynn
**Created:** 2026-12-27

## Summary

The editor opens SVG files that Donner cannot trust. A sandbox moves the code that reads them into a
child process with few rights, so that a bug there does not expose the user's files. The editor then
has to read messages from a process that an attacker may control. The code that decodes those
messages is the new trust boundary.

This design decides how messages are described and decoded:

- **Messages are plain C++20 structs with a hand-written list of their fields.** One list drives
  encoding, decoding and limits. There is no code generator, no reflection and no new dependency.
- **Decoding is bounded and does not copy.** Every size, count and depth has a limit, and strings,
  bytes and lists are views into the received buffer.
- **Checking the meaning of a message is a separate step.** The codec promises that a message is
  well formed. It does not promise that its values make sense.

C++26 reflection can later replace the hand-written list without changing the encoded bytes, once
every compiler that Donner ships with supports it.

## Goals

- **Safe with a hostile peer.** Any input gives a message or an error value. It does not crash, read
  outside the buffer, or use memory or time out of proportion to its size.
- **Works on every toolchain that Donner ships with:** Clang on Linux, Apple Clang on macOS, GCC for
  programs that embed Donner, and Emscripten.
- **One description of each message.** Encoder, decoder and limits cannot disagree about the fields.
  `//donner/base/ipc:message_codec_fuzzer` fails if they do.
- **No copies in the codec.** Document text and pixels are large. A caller that needs its own copy
  makes it, visibly.
- **Errors that explain themselves:** which field, at which byte, what was found and what was
  allowed.
- **Small.** The codec has what the first protocol needs, and is independent of the editor, SVG and
  the ECS.

## Non-Goals

- A general RPC framework: no services, futures, message pipes, or passing of handles.
- Reading messages from another version of Donner. Both processes come from one build.
- Bringing back the removed prototype that [0023](0023-editor_sandbox.md) describes.
- Hiding information from the child. It sees the document that it parses.
- A child process in the browser editor. A web page cannot start one, and the browser already
  isolates the page.
- Starting processes, or `seccomp` and Seatbelt rules. [Later steps](#hardening-later) build on this
  design, but are not decided here.

## Next Steps

- Define the first protocol, which loads a document, with its semantic checks and a layout test.
- Measure how much code each message type adds to an optimized build, and record the result under
  [Costs](#costs).

## Implementation Plan

[#3842](https://github.com/jwmcglynn/donner/issues/3842) tracks this work.

- [x] Milestone 1: Codec
  - [x] Frame header, field list, limits and errors in `donner/base/ipc`
  - [x] Unit tests, fuzzer and seed corpus
- [ ] Milestone 2: First protocol, inside one process
  - [ ] Messages to load a document and to return the result, one `MessageSet` per direction
  - [ ] Semantic checks that turn each message into types of the editor
  - [ ] A layout test and a fuzzer for the protocol, including the semantic checks
  - [ ] Record a session to a file, and replay it
- [ ] Milestone 3: Child process
  - [ ] Transport over a socket pair, with a deadline for each reply
  - [ ] Editor behavior when the child crashes, stops answering, or sends an invalid message
- [ ] Milestone 4: Operating system restrictions
  - [ ] Linux, with a test that a forbidden system call ends the child
  - [ ] macOS, with a test that the child cannot open a file or a network connection
- [ ] Milestone 5: Shared memory for pixels, only if measurements show that copying is too slow

## The Decision

### What was compared

| Approach                            | Compiles everywhere today  | Copies                   | Dependencies                             | Assessment                                       |
| ----------------------------------- | -------------------------- | ------------------------ | ---------------------------------------- | ------------------------------------------------ |
| C++26 reflection                    | No, only GCC 16            | None needed              | None                                     | Best source form later                           |
| C++23 or C++20 aggregate reflection | Partly, see below          | None needed              | None, or a small library                 | Saves little, hides the wire order               |
| Interface language with a generator | Yes, as it emits plain C++ | Depends on the generator | Generator in both Bazel and CMake builds | Worth it with many messages or a second language |
| **Hand-written field list, C++20**  | **Yes**                    | **None**                 | **None**                                 | **Chosen**                                       |

### Toolchain evidence

Small programs were checked with `-fsyntax-only -fno-exceptions -fno-rtti -Wall`. "Yes" means the
program was accepted. These checks do not link or run anything.

| Feature                                                  | Clang 18.1.3, libstdc++ 13 | Clang 19.1.1, libstdc++ 13 | Clang 23.1.5, libc++ (Donner's Linux toolchain) | Emscripten 5.0.5 | GCC 13.3.0 | Apple Clang |
| -------------------------------------------------------- | -------------------------- | -------------------------- | ----------------------------------------------- | ---------------- | ---------- | ----------- |
| C++26 reflection (`^^T`, `<meta>`)                       | No                         | No                         | No                                              | No               | No         | Not tested  |
| C++26 structured binding pack                            | No                         | No                         | Yes                                             | Yes              | No         | Not tested  |
| C++23 `std::expected`                                    | No                         | Yes                        | Yes                                             | Yes              | Yes        | Not tested  |
| C++20 count of aggregate members                         | Yes                        | Yes                        | Yes                                             | Yes              | Yes        | Not tested  |
| C++20 member names from `std::source_location`           | Yes                        | Yes                        | Yes                                             | Yes              | Yes        | Not tested  |
| The codec in `donner/base/ipc`, its tests and its fuzzer | Yes                        | Yes                        | Yes                                             | Yes              | Yes        | Not tested  |

The compiler projects say the same about reflection (P2996):

- [Clang](https://clang.llvm.org/cxx_status.html) lists it as "No". Clang 23.1.5 has an internal
  front-end option that parses `^^`, but it rejects a struct as an "unknown or unimplemented
  reflectable entity".
- [GCC](https://gcc.gnu.org/projects/cxx-status.html) supports it from version 16, with
  `-std=c++26 -freflection`. It describes its C++26 support as experimental.
- [Apple](https://developer.apple.com/xcode/cpp/) lists the C++26 features of Xcode. Reflection is
  not among them.

### Why not C++26 reflection now

GCC 16 is the only released compiler here that has it, and Donner builds its own products with
Clang. A build step with a second compiler could generate code from reflected structs, but that is a
code generator with a more fragile toolchain.

Reflection would also save less than it seems. It knows the name, type and order of each member. It
does not know how long a string may be or which enum value is the last, so limits still have to be
written next to each member.

### Why not aggregate reflection

C++20 can already count and bind the members of a struct, and find their names with
`std::source_location`. Doing so needs one branch for each number of members, or the C++26
structured binding pack, which two of the five compilers accept. Names come from parsing text that
the standard does not specify. The C++23 library adds nothing to this. `std::expected` is missing
with Clang 18 and libstdc++ 13, and Donner has its own `Expected`.

The main objection is safety: moving a member in a struct would silently change the wire format, and
limits still need a second list. The codec uses only the count of members, to reject a field list
that leaves one out.

### Why not an interface language now

[Mojo](https://chromium.googlesource.com/chromium/src/+/HEAD/mojo/public/tools/bindings/README.md)
shows what a mature system provides: validation of each message before it is dispatched, versioning,
and bindings for several languages. Its runtime is part of Chromium, so Donner would write its own
generator, and would then maintain a parser, an emitter, and rules for Bazel and CMake for a handful
of messages in one language.

Existing serializers do not fit this boundary without work of their own:

- [Cap'n Proto](https://capnproto.org/cxx.html) reads in place, but its documentation says "You
  should not attempt to decode Cap'n Proto messages from sources you don't trust at this time." It
  also prefers exceptions, which Donner disables.
- [FlatBuffers](https://flatbuffers.dev/languages/cpp/) reads in place after an optional verifier
  has run. Reads are not checked if a caller forgets it. Its limits are depth and the number of
  tables, not a limit for each field.

A generator becomes worthwhile when there are several dozen message types, or when a second language
has to read them. It would emit the same structs and field lists, so callers and encoded bytes would
stay as they are.

### Costs

- **Dependencies:** none are new. The codec uses `Expected` and `Utils.h` from `//donner/base`. That
  target also contains the ECS registry header, so the build graph includes EnTT, but no file of the
  codec includes it.
- **Binary size:** not measured. Bounds checks and byte access are ordinary functions in one source
  file. Templates only connect them to the members of each message, to limit what each message adds.

## Proposed Architecture

```mermaid
flowchart LR
  subgraph Child["Child process: not trusted"]
    parser["Parse and draw the SVG"]
  end
  subgraph Editor["Editor process: trusted"]
    transport["Transport: private buffer"]
    codec["Codec: is it well formed?"]
    semantic["Semantic checks: does it make sense?"]
    ui["Editor"]
  end
  parser -- "bytes" --> transport --> codec -- "views" --> semantic -- "editor types" --> ui
  ui -- "requests" --> parser
```

### Describing a message

```cpp
struct LoadDocument {
  static constexpr std::uint32_t kMessageType = 1;

  std::uint64_t documentId = 0;
  std::string_view source;

  static constexpr auto Fields() {
    return std::tuple{ipc::Field{"documentId", &LoadDocument::documentId},
                      ipc::Field{"source", &LoadDocument::source, 16 * 1024 * 1024}};
  }
};
```

A field can be a `bool`, a fixed-width integer, a `double`, an enum, a string, bytes, another
message, or a `List` of messages. The following are compile errors, which
`//donner/base/ipc:message_codec_tests` checks with static assertions on the underlying conditions:

- a field list that leaves out a member of the struct or lists one twice,
- a message with a base class,
- a string, byte span or list without a limit, or an enum without its last value, and
- any other type, such as `std::string` or a pointer. `long` and `std::size_t` are accepted only on
  platforms where they are the same type as a fixed-width integer.

The check for members that were left out catches mistakes in ordinary message structs. It is not
complete: C++20 cannot list the members of a struct, so the codec counts them, and some types end
the count early. Examples are a member whose class has an unconstrained constructor template, and a
reference in a message with its own `operator=`. Unions are not checked. A member that is missed
this way is not sent, and keeps its default value after decoding.

### Encoding

A frame is a 16-byte header and a payload. The header has four 32-bit numbers: magic number,
version, message type, and payload size. The payload is the fields in order, without padding or
tags. The comment at the top of `MessageCodec.h` defines the format exactly.

- **Byte order and alignment.** Numbers are little-endian and are assembled from single bytes, so
  neither the host byte order nor the alignment of the buffer matters. The codec does not offer a
  view of an array of numbers, since such a view would depend on both.
- **One encoding for each message.** `bool` is 0 or 1, enums are in range, sizes match exactly, and
  bytes that belong to no field are an error. This makes a strong fuzzing check possible: a message
  that decodes must encode to the same bytes.
- **Lists have a size in bytes** as well as a count. A reader can step over a nested list without
  reading it, so visiting a whole tree takes time linear in its size.

### Reading

`MessageSet::Decode` checks the whole message once, including every element of every list. It then
returns a struct with views into the buffer. `List::forEach` decodes elements one at a time, so no
list needs memory for its elements.

The parameter is marked `UTILS_LIFETIME_BOUND`. Clang 23.1.5 with libc++ rejects a call that decodes
a temporary buffer and keeps the result; Clang 18 and 19 with libstdc++ 13 accept it. This is a
compiler diagnostic for simple mistakes, not a guarantee.

### Limits

Each limit has a purpose, and no limit has a permissive default: a protocol that sets none accepts
only messages without a payload.

| Limit                    | Set in          | Prevents                                                |
| ------------------------ | --------------- | ------------------------------------------------------- |
| Payload size             | `MessageLimits` | A header that makes the receiver allocate a huge buffer |
| Size or count of a field | `Fields()`      | One field that uses up the whole message                |
| Depth                    | `MessageLimits` | Stack overflow from a list inside a list                |
| Elements in one message  | `MessageLimits` | Many small lists that are each within their own limit   |

The transport must call `MessageSet::DecodeHeader` as soon as it has 16 bytes, and allocate memory
for the payload only if that succeeds. The codec itself allocates nothing while decoding.

### Versions

Both processes come from the same build, so they must have exactly the same version. There is no
negotiation, and there are no optional fields for older peers. Such fields double the number of
states that a decoder must handle, and an attacker chooses which one it gets.

The version changes when the encoding or the meaning of a message changes. A test that spells out
the bytes of a message fails when its layout changes by accident. The codec has one,
`MessageCodecLayout.GoldenBytes`, and each protocol needs its own.

### Semantic checks

The codec and the semantic checks answer different questions, and stay in different code. The codec
is generic. The semantic checks belong to one protocol and may need state that the codec does not
have.

| Codec                                                  | Semantic checks                                                        |
| ------------------------------------------------------ | ---------------------------------------------------------------------- |
| The string has at most 64 bytes, all inside the buffer | The string is valid UTF-8                                              |
| The number has 8 bytes                                 | The number is finite, and in the range of a coordinate                 |
| The bitmap has at most this many bytes                 | Width, height and row size match the number of bytes, without overflow |
| The enum has a known value                             | This message is allowed in the current state                           |
| The id is an integer                                   | The id belongs to a request that is still open                         |

A semantic check takes a decoded message and returns a type of the editor, or an error. Editor code
should take only those types, never a decoded message. When the first protocol exists, the build
rules of its target should restrict who can see the messages.

### Shared memory

If the peer can change bytes while the editor reads them, a value can be checked and then replaced
before it is used. This is a time-of-check to time-of-use bug. The rules are:

1. **Decode private memory only.** Data that arrives through a pipe or socket already is. Copy a
   message out of shared memory before decoding it.
2. **Use shared memory for pixels only.** Their size and format travel in a normal message. The
   editor copies or uploads them once, and never makes a decision based on a value that it reads
   from them.

The codec cannot see whether memory is shared, so it does not enforce the first rule. As a second
line of defense, `List::forEach` repeats every bounds check. If a changed size no longer fits, it
returns an error instead of reading outside the buffer, which
`MessageCodec.ListDetectsBufferChangeAfterDecoding` tests. The contents of strings and numbers can
still change, so this does not replace the copy. `List::forEach` also does not repeat the checks of
depth and of the total number of elements. After a change, a caller that visits nested lists
recursively could go deeper than the limit allows.

### Recording and replay

A recording is a file header followed by the frames exactly as they were received, each with its
direction and time. The transport writes it, and the codec needs no support for it. A recorded file
is as untrusted as a live peer and goes through the same decoder, limits and semantic checks.

A recording can be replayed only by a build with the same protocol version. It contains the user's
document, so recording must be off unless the user turns it on.

## Security / Privacy

**Trust boundary.** The child is not trusted from the first byte, since it may be under the control
of the document that it parsed. The editor trusts nothing from it except through the codec and the
semantic checks. The child trusts the editor, but decodes requests with the same code.

| Attack                                          | Defense                                                                                   | Test target                                                                              |
| ----------------------------------------------- | ----------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------- |
| Sizes and offsets that point outside the buffer | Every read is checked against the end of its list or message                              | `//donner/base/ipc:message_codec_fuzzer`, `//donner/base/ipc:message_codec_tests`        |
| Integer overflow in a size                      | Sizes are compared with the bytes that remain, not added; counts are 64-bit during checks | `//donner/base/ipc:message_codec_tests`                                                  |
| Huge allocation from a small message            | The codec allocates nothing while decoding, and the header is checked first               | `//donner/base/ipc:message_codec_tests` for the header; the transport needs its own test |
| Stack overflow from nesting                     | Depth limit                                                                               | `//donner/base/ipc:message_codec_tests`                                                  |
| Many elements in few bytes                      | Element limit; an element must have at least one field                                    | `//donner/base/ipc:message_codec_tests`                                                  |
| A message sent in the wrong direction           | One `MessageSet` for each direction                                                       | `//donner/base/ipc:message_codec_tests`                                                  |
| Values that are valid but wrong                 | Semantic checks                                                                           | Milestone 2                                                                              |
| Terminal or log injection through an error      | Errors hold only numbers and names from the receiver's schema                             | `//donner/base/ipc:message_codec_tests`                                                  |
| Changing a message after it was checked         | Private copy before decoding                                                              | Milestone 5, before any shared memory                                                    |
| Never answering                                 | Deadline for each reply                                                                   | Milestone 3                                                                              |

After an error, the stream has no reliable next frame. The editor must end the child instead of
searching for one.

### Hardening later

The operating system restrictions do not depend on the message format, but the format has to leave
room for them. The child needs only a connected socket and memory. It receives document bytes in a
message instead of a path, so it does not have to open a file. Images and fonts that a document
refers to are requests to the editor, which applies the same rules as today.

This allows strict rules later: on Linux, a small list of system calls after startup, with resource
limits and no inherited file descriptors; on macOS, a profile that denies files and network access.
Drawing with Metal inside the macOS child needs access to more system services, so the first version
should draw on the CPU there, or send no pixels at all. Neither profile has been tested.

Until those rules exist, a child process contains crashes but not an attacker who can run code.

## Testing and Validation

- `//donner/base/ipc:message_codec_tests` covers the exact bytes of a message, every field type,
  every truncation point with and without a matching header, each limit at and past its boundary,
  every alignment up to 8 bytes, wrong magic numbers, versions and types, values out of range, and
  that views point into the input.
- `//donner/base/ipc:message_codec_fuzzer` replays its corpus, and the Fuzz workflow mutates it. For
  each input that decodes, it checks that encoding gives the same bytes, that views stay inside the
  input, and that the frame is incomplete without its last byte. It also corrects the header of each
  input, so that mutations reach the payload. Two more checks go beyond decoding the input: a
  message built from the input must encode and decode to the same values, and lists must stay inside
  the buffer when its bytes change after decoding.
- Each protocol adds a layout test, and a fuzzer that includes its semantic checks.

Three gaps remain. The GCC consumer workflow, the Emscripten builds and the generated CMake build
compile only what their programs use, so they do not compile the codec until a program uses it. No
test runs on a big-endian host. The CMake build leaves out all fuzzers, so the fuzzer runs only with
Bazel.

## Alternatives Considered

- **A field number for each field, as in Protocol Buffers.** It lets old and new versions talk to
  each other, which this boundary does not need, and allows several encodings of one message.
- **Offsets instead of sizes, as in FlatBuffers and Cap'n Proto.** Random access to fields is
  faster, but offsets can overlap or form loops, which needs more checks.
- **Copying each message to an owned struct.** It is simpler for callers, but doubles the memory for
  each document and bitmap.
- **Drawing commands of `RendererInterface` as the protocol.** Every renderer change would become a
  protocol change, and the child would see a large interface.
- **JSON.** Text cannot carry pixels well, and its parser would become part of the trust boundary.

## Reversibility

Only the target `//donner/base/ipc` is added, and nothing depends on it, so deleting the directory
undoes this step. Since versions must match exactly, the format can change in any release without a
migration. Recordings from older builds then stop working.

## Open Questions

- Does the first protocol return pixels, or a description of the document that the editor draws?
  Pixels need larger messages, and a description needs more semantic checks.
- How large do real documents and bitmaps get? The limits of the first protocol should come from
  measurements.
- Is one child per document worth its memory? It would keep one document from affecting another.
- Should `Expected` and `Utils.h` move to a target without the ECS header? The child process would
  then have a smaller build graph.
- Does the codec compile with Apple Clang? `//donner/base/ipc:message_codec_tests` answers this when
  it runs in the macOS CI job.
