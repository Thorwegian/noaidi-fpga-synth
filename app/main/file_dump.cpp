// file_dump.cpp — files to and from the storage over MIDI (see file_dump.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "file_dump.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "external_heap.hpp"
#include "file_dump_core.hpp"
#include "midi_out.h"
#include "preset_file.h"
#include "safe_file.hpp"
#include "storage.h"
#include "task_priority.h"

namespace file_dump {

namespace {

constexpr const char *tag = "file_dump";

constexpr int task_stack = 4096;

// The synth's device ID. Nothing sets it, so it is the lowest, and the
// synth takes what is sent to it or to every device.
constexpr uint8_t device_id = 0x00;

// The longest file a transfer carries. It is whole in the PSRAM while it
// travels.
constexpr std::size_t file_capacity = 1u << 20;

// How long the other end may be silent in the middle of a transfer before
// it is taken to be gone.
constexpr int patience_ms = 5000;

// A file gathers and waits in the PSRAM: a large buffer, filled and emptied
// in sequence.
using File = std::vector<uint8_t, ExternalAllocator<uint8_t>>;

struct Incoming {
    uint8_t source;
    uint8_t length;
    std::array<uint8_t, payload_max> payload;
};

constexpr int queue_length = 8;

QueueHandle_t s_queue;

// The message the task is at. Its parsed form looks into it, so what a
// transfer keeps of a message it copies before the next is waited for.
Incoming s_incoming;

// The other end of a transfer: the MIDI port it is on, and its device ID.
struct Peer {
    uint8_t source;
    uint8_t device;
};

bool addressed(uint8_t destination) {
    return destination == device_id || destination == all_devices;
}

void send(const Frame &frame, uint8_t source) {
    midi_out_send_sysex(frame.bytes().data(), frame.bytes().size(),
                        midi_out_only(source));
}

void send(Peer peer, Handshake handshake, uint8_t number = 0) {
    send(flag(peer.device, handshake, number), peer.source);
}

// The next message, parsed; nothing when none comes in time.
std::optional<Message> next(TickType_t ticks) {
    if (xQueueReceive(s_queue, &s_incoming, ticks) != pdTRUE) {
        return std::nullopt;
    }
    return parse(std::span(s_incoming.payload).first(s_incoming.length));
}

// A transfer is running, and another is asked for: the one who asks is
// told no. True when the message asked for one.
bool refuse_another(const Message &message) {
    if (const Header *header = std::get_if<Header>(&message)) {
        send(Peer{s_incoming.source, header->source}, Handshake::cancel);
        return true;
    }
    if (const Request *request = std::get_if<Request>(&message)) {
        send(Peer{s_incoming.source, request->source}, Handshake::cancel);
        return true;
    }
    return false;
}

std::string on_storage(std::string_view path) {
    return std::string(STORAGE_ROOT "/") + std::string(path);
}

// ---- a file that comes --------------------------------------------------------------------------------

// A file to its place on the storage, whose folders are made when they are
// not there. A preset's name is held against the other presets of its
// folder (a name is not another's in other letter case). False, and the
// reason logged, when it is not stored.
bool store(const std::string &path, const File &file) {
    for (std::size_t end = path.find('/'); end != std::string::npos;
         end             = path.find('/', end + 1)) {
        // One that is there already stays as it is.
        mkdir(on_storage(path.substr(0, end)).c_str(), 0775);
    }
    if (path.ends_with(preset_extension)) {
        const std::size_t name_at = path.rfind('/') + 1;
        const std::string folder =
                name_at == 0 ? std::string(STORAGE_ROOT)
                             : on_storage(path.substr(0, name_at - 1));
        const std::string stem = path.substr(
                name_at, path.size() - name_at - preset_extension.size());
        if (const char *refusal =
                    preset_name_refusal(folder.c_str(), stem.c_str())) {
            ESP_LOGW(tag, "%s: %s", path.c_str(), refusal);
            return false;
        }
    }
    std::string error;
    if (!safe_file::save(
                on_storage(path),
                std::string(reinterpret_cast<const char *>(file.data()),
                            file.size()),
                error)) {
        ESP_LOGW(tag, "%s: %s", path.c_str(), error.c_str());
        return false;
    }
    ESP_LOGI(tag, "%s stored, %u bytes", path.c_str(),
             static_cast<unsigned>(file.size()));
    return true;
}

// A header has come: its file is taken, packet by packet, and stored.
void take(const Header &header, uint8_t source) {
    if (!addressed(header.destination)) {
        return;
    }
    const Peer peer{source, header.source};
    const std::optional<std::string> path = path_of(header.name);
    struct stat there;
    if (!path || !path_may_be_written(*path)
        || (stat(on_storage(*path).c_str(), &there) == 0
            && S_ISDIR(there.st_mode))) {
        ESP_LOGW(tag,
                 "\"%.*s\" is no name for a file on the storage: not taken",
                 static_cast<int>(header.name.size()), header.name.data());
        send(peer, Handshake::cancel);
        return;
    }
    Receiver<File> receiver;
    if (!receiver.begin(header, file_capacity)) {
        ESP_LOGW(tag, "%s: %u bytes are more than a transfer carries",
                 path->c_str(), static_cast<unsigned>(header.length));
        send(peer, Handshake::cancel);
        return;
    }
    send(peer, Handshake::ack);

    const auto stored = [&] {
        return !receiver.file().empty() && store(*path, receiver.file());
    };

    while (true) {
        const std::optional<Message> message = next(pdMS_TO_TICKS(patience_ms));
        if (!message) {
            ESP_LOGW(tag, "%s: the sender fell silent", path->c_str());
            send(peer, Handshake::cancel);
            return;
        }
        if (refuse_another(*message)) {
            if (s_incoming.source == peer.source) {
                return; // the sender began anew: this one is over
            }
            continue;
        }
        if (s_incoming.source != peer.source) {
            continue;
        }
        if (const DataPacket *packet = std::get_if<DataPacket>(&*message)) {
            if (!addressed(packet->destination)) {
                continue;
            }
            const Answer answer = receiver.packet(*packet);
            if (answer.over) {
                ESP_LOGW(tag, "%s: given up at packet %u", path->c_str(),
                         static_cast<unsigned>(answer.number));
                send(peer, *answer.handshake, answer.number);
                return;
            }
            if (answer.whole) {
                // The file is stored before the last packet is answered,
                // so its ACK is the file on the storage. The flash takes
                // its time: the sender is asked to wait.
                send(peer, Handshake::wait, answer.number);
                send(peer, stored() ? Handshake::ack : Handshake::cancel,
                     answer.number);
                return;
            }
            send(peer, *answer.handshake, answer.number);
        } else if (const Flag *said = std::get_if<Flag>(&*message)) {
            if (!addressed(said->destination)) {
                continue;
            }
            if (said->handshake == Handshake::cancel) {
                ESP_LOGW(tag, "%s: the sender gave up", path->c_str());
                return;
            }
            if (said->handshake == Handshake::end_of_file) {
                // Only a file of unknown length is still here at its end,
                // or one that came short. The specification has no answer
                // to an end of file, so only a failure is told.
                if (!receiver.end() || !stored()) {
                    send(peer, Handshake::cancel, said->number);
                }
                return;
            }
        }
    }
}

// ---- a file that goes ---------------------------------------------------------------------------------

// A file from the storage, whole. Nothing when it is not there, or is
// longer than a transfer carries.
std::optional<File> read(const std::string &path) {
    FILE *in = std::fopen(on_storage(path).c_str(), "rb");
    if (in == nullptr) {
        return std::nullopt;
    }
    std::optional<File> file;
    if (std::fseek(in, 0, SEEK_END) == 0) {
        const long size = std::ftell(in);
        if (size >= 0 && static_cast<std::size_t>(size) <= file_capacity
            && std::fseek(in, 0, SEEK_SET) == 0) {
            file.emplace(static_cast<std::size_t>(size));
            if (std::fread(file->data(), 1, file->size(), in) != file->size()) {
                file.reset();
            }
        }
    }
    std::fclose(in);
    return file;
}

// A file is asked for: its header goes, and then its packets, each when the
// other end has taken the one before, or at the specification's pace to an
// end that says nothing.
void give(const Request &request, uint8_t source) {
    if (!addressed(request.destination)) {
        return;
    }
    const Peer peer{source, request.source};
    const std::optional<std::string> path = path_of(request.name);
    const std::optional<File> file =
            path && path_is_inside(*path) ? read(*path) : std::nullopt;
    const std::optional<Frame> first =
            file ? header(peer.device, device_id, request.type, file->size(),
                          request.name)
                 : std::nullopt;
    if (!first) {
        ESP_LOGW(tag, "\"%.*s\" is no file to give",
                 static_cast<int>(request.name.size()), request.name.data());
        send(peer, Handshake::cancel);
        return;
    }
    send(*first, peer.source);

    Sender sender(*file);
    while (true) {
        const std::optional<Message> message =
                next(pdMS_TO_TICKS(sender.wait_ms(patience_ms)));
        Sender::Next step;
        if (!message) {
            step = sender.silence();
        } else if (refuse_another(*message)) {
            if (s_incoming.source != peer.source) {
                continue;
            }
            step = Sender::Next::stop; // the receiver asked anew
        } else if (const Flag *said = std::get_if<Flag>(&*message);
                   said != nullptr && s_incoming.source == peer.source
                   && addressed(said->destination)) {
            step = sender.on(*said);
        } else {
            continue;
        }
        switch (step) {
        case Sender::Next::packet:
            send(sender.packet(peer.device), peer.source);
            break;
        case Sender::Next::wait:
            break;
        case Sender::Next::end_of_file:
            send(peer, Handshake::end_of_file);
            ESP_LOGI(tag, "%s given, %u bytes", path->c_str(),
                     static_cast<unsigned>(file->size()));
            return;
        case Sender::Next::cancel:
            send(peer, Handshake::cancel);
            [[fallthrough]];
        case Sender::Next::stop:
            ESP_LOGW(tag, "%s: not given whole", path->c_str());
            return;
        }
    }
}

// ---- the task -----------------------------------------------------------------------------------------

void file_dump_task(void *) {
    while (true) {
        const std::optional<Message> message = next(portMAX_DELAY);
        if (!message) {
            continue;
        }
        // A packet or a handshake with no transfer running is nobody's.
        if (const Header *header = std::get_if<Header>(&*message)) {
            take(*header, s_incoming.source);
        } else if (const Request *request = std::get_if<Request>(&*message)) {
            give(*request, s_incoming.source);
        }
    }
}

} // namespace

void init() {
    // In the PSRAM: read and written by tasks alone, one message after the
    // other.
    s_queue = xQueueCreateWithCaps(queue_length, sizeof(Incoming),
                                   MALLOC_CAP_SPIRAM);
    if (s_queue == nullptr) {
        ESP_LOGE(tag, "failed to create the queue");
        return;
    }
    if (xTaskCreatePinnedToCore(file_dump_task, "file_dump", task_stack,
                                nullptr, TASK_PRIORITY_FILE_DUMP, nullptr, 0)
        != pdPASS) {
        ESP_LOGE(tag, "failed to create the task");
    }
}

bool received(std::span<const uint8_t> payload, uint8_t source) {
    if (payload.size() > payload_max
        || std::holds_alternative<std::monostate>(parse(payload))) {
        return false;
    }
    if (s_queue == nullptr) {
        return true;
    }
    // The caller is a MIDI input's task, which is never held up: the copy
    // is made on its stack and handed over without a wait.
    Incoming incoming;
    incoming.source = source;
    incoming.length = static_cast<uint8_t>(payload.size());
    std::copy(payload.begin(), payload.end(), incoming.payload.begin());
    if (xQueueSend(s_queue, &incoming, 0) != pdTRUE) {
        ESP_LOGW(tag, "a message dropped: the task is %d behind", queue_length);
    }
    return true;
}

} // namespace file_dump
