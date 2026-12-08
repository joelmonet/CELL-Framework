# Communication between plug-ins in a session

The `cell::session` API in `<cell/session_link.hpp>` lets participating
plug-ins exchange small messages through local shared memory. Each
publisher has a short-lived token and can serve multiple independent readers.
Linked plug-ins can live in separate format modules or host processes on
the same desktop when the host allows shared memory. The platform path
covers Linux, macOS and Windows.

Use the [REAPER JSFX bridge](JSFX-SESSION-LINK.md) to exchange normalized
values with JSFX through a Lua relay.

Possible uses include a level meter on another track, an envelope
from a kick track for ducking, or a shared macro for a group of plug-ins.
A publisher sends up to 64 bytes per update. A receiver gets the latest
complete version. A newer update can replace one the receiver missed.

## Connect on the control thread

1. Create a `cell::session::Publisher` and make its `token()` available to
   the intended peers. A host can pass it to plug-ins in one project, or a
   product can offer a link field that the project operator fills in.
2. Call `cell::session::Subscriber::connect(token)` on the receiving
   instance. Treat failure as an unavailable link.
3. Configure links outside audio processing. Stop or synchronize the
   relevant callback before moving, replacing or destroying an endpoint.

For two-way communication, configure a publisher and subscriber in each
direction.

An instance attaches only by the token supplied to it. Each publisher
creates a fresh token, including when two open projects have the same name.
Keep the token within the intended project. Store product routing intent
such as a track selection in project state and establish a fresh link
when reopening the project.

## Publish and receive during audio processing

```cpp
// Both endpoints were prepared on the control thread.
// This product defines ENV1 as one float containing a linear envelope.
constexpr std::uint32_t envelopeV1 = 0x454e5631;
const float envelope = measuredEnvelope;
sender.publish(envelopeV1, std::as_bytes(std::span(&envelope, 1)),
               transport.samplePositionValid ? transport.samplePosition
                                             : cell::session::noSamplePosition);

cell::session::Message message;
if (receiver.read(message) == cell::session::ReadResult::updated &&
    message.schema == envelopeV1 && message.size == sizeof(float)) {
    float value{};
    std::memcpy(&value, message.data.data(), sizeof(value));
    if (std::isfinite(value)) applyEnvelope(value);
}
```

Use a versioned schema and validate fields before applying them. The
transport uses fixed memory and makes one bounded read attempt. A reader
can skip a busy write and try at its next callback. Sequence numbers let
the product detect skipped updates. A sample-position field is available
when the publisher has a usable clock. Host scheduling still determines
which callback sees the update. For a sample-aligned audio feed or an
event that must be delivered, use the host's audio, sidechain, or MIDI
routing.

A clean publisher shutdown reports `closed` to attached readers. A host
crash can leave a reader waiting on its last revision. A product should
expire that value on its own timeout and return to its local setting.
POSIX removes the shared-memory name on clean shutdown. After a crash,
the OS may retain the small named object.
