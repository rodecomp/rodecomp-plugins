#include "Server.h"

#include "PerfMonitorApi.h"

#include "Monitor.h"
#include "Report.h"
#include "RoPlugin.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

namespace perf {
  namespace {
    using Json = jsoncons::ojson;

    SOCKET g_listener = INVALID_SOCKET;
    std::atomic<int> g_port;
    const char* g_version;

    struct Parameter {
      const char* name;
      const char* type;
      const char* description;
    };

    struct Tool {
      const char* report;
      const char* description;
      Parameter parameters[10];
      bool changes = false;  // changes what the monitor does (not the game): not read-only
    };

    constexpr Parameter kSeconds = {"seconds", "number", "How far back to look, in seconds. Ignored when from_s is given."};
    constexpr Parameter kFrom = {"from_s", "number",
                                 "Start of an exact span, in t_s seconds (PerfMonitor's clock: perf_now, perf_capture and every t_s)."};
    constexpr Parameter kTo = {"to_s", "number", "End of the exact span started by from_s. Default: now."};
    constexpr Parameter kThread = {"thread", "number", "Thread id from perf_threads. Default: the game's main thread."};

    constexpr Parameter kGpuFrames = {"frames", "number", "Latest completed DX12 frames, 1 to 2048, default 512. Requires RENDERERDX12_GPUTIME=1."};
    const Tool kTools[] = {
      {"frame_timeline", "Calibrated CPU and GPU event times in microseconds from the first publication.", {kGpuFrames}},
      {"present_stalls", "Worker handoff delay by distance from last presentation request.", {kGpuFrames}},
      {"queue_latency", "Packet and worker queue latency in microseconds.", {kGpuFrames}},
      {"command_lists", "Per-frame DX12 lists, execution calls and replay CPU cost.", {kGpuFrames}},
      {"callback_costs", "Stage CPU times in microseconds with named GPU intervals.", {kGpuFrames}},
      {"gpu_idle", "Gaps between consecutive GPU frame timestamp spans, in microseconds.", {kGpuFrames}},
      {"revision_costs", "Per-frame draw latency and GPU time by cache decision.", {kGpuFrames}},
      {"gpu_snapshot", "Pass history, cache hits and CPU pipeline for exactly the same completed frames, in retirement order.", {kGpuFrames}},
      {"cache_stats", "World geometry replay, opaque colour/depth and shadow visibility hits over completed DX12 frames. Bypasses are not cache lookups.", {kGpuFrames}},
      {"frame_pipeline", "Per-frame DX12 sequence and fence. QPC intervals from game publish to render completion, queued submit and worker signal; GPU duration is independent.", {kGpuFrames}},
      {"gpu_history", "GPU millisecond history and p50/p95/p99 by marker, including zero on frames where the pass did not run.", {kGpuFrames}},
      {"gpu_passes", "Average GPU milliseconds per completed frame by timestamp interval ending at each named marker.", {kGpuFrames}},
      {"summary",
       "Start here. Frames per second, frame time percentiles, and where the average frame goes: each part of the game's frame "
       "(the named exe function it times) with its own milliseconds per frame, plus scene size, process CPU and memory, and "
       "connection latency. The zones add up to frame_ms.avg; a zone with `in` runs inside that zone and its ms leaves "
       "out the zones inside it (with_children_ms includes them). measuring_cost is what timing the zones costs per frame. "
       "updates_low_s: 1% and 0.1% low update rates. renderer (null under DirectX 9): a plugin renderer's own last second, "
       "frames submitted to it and presents per second (submitted frames are not displayed frames), CPU ms per call of its "
       "opaque, ground, alpha, queue and present stages, and with DirectX 12 its command counters per frame. "
       "renderer.v2 (schema 2, RendererCore 2.1+): per-stage draws/vertices/triangles/cpu_ms, construction per game frame "
       "(ground, model, sprite, ui, capture, snapshot), sort, allocations, queue batching, render-thread waits, uploads, "
       "live textures, and the native driver's GPU time, fence waits, uploads, VRAM usage/budget and queue depth (null "
       "when the driver does not report). "
       "Default window: 5 s.",
       {kSeconds, kFrom, kTo}},
      {"history",
       "One row per second of the run: fps, frame time p50/p99/max, CPU, memory, ping, TCP round trip, bytes in and out, 1% low "
       "update rate, and a plugin renderer's submitted frames and presents per second and queue/present CPU ms (null without one). "
       "Default: the last 120 s.",
       {kSeconds}},
      {"frames",
       "Frames one by one: when, how long, the actor count, the milliseconds each part took (its own time), and for frames "
       "at least message_min_ms long the slowest window message the game handled in it. Without from_s: the latest frames. "
       "With from_s: the frames from from_s to to_s, oldest first, at most count of them; next_from_s continues.",
       {kFrom,
        kTo,
        {"count", "number", "Frames to return. Default 600, at most 65535."},
        {"message_min_ms", "number", "Frames at least this long show their slowest window message. Default 20."}}},
      {"hitches",
       "The frames that took much longer than the usual one, worst first, each with the parts that took the time, the resource "
       "loads and packet handlers that were slow inside it, and what the sampler saw the main thread doing. Also lists map loads. "
       "Default window: 60 s.",
       {kSeconds,
        kFrom,
        kTo,
        {"min_ms", "number", "Frames at least this long count. Default: 2.5 times the median frame."},
        {"limit", "number", "Hitches to return. Default 15."}}},
      {"hotspots",
       "The functions a thread spends its time in, from stack samples: self_pct is time in the function itself, total_pct "
       "includes what it calls. On the main thread the percentages are of wall time, so waiting (Sleep, Present) shows too. "
       "Exe functions are plain names, others are module!function. sample_rate_hz is the rate achieved over the window. "
       "Default window: 30 s.",
       {kSeconds, kFrom, kTo, kThread, {"limit", "number", "Functions to return. Default 40."}}},
      {"flamegraph",
       "The call tree of a thread from stack samples: each node has the samples in it and below it, and its own. Use focus to "
       "root the tree at one function (all its calls merged) and min_pct to prune. sample_rate_hz is the rate achieved over "
       "the window. Default window: 30 s.",
       {kSeconds,
        kFrom,
        kTo,
        kThread,
        {"focus", "string", "Function name as it appears in hotspots, e.g. CWorld::OnProcess. Default: the whole thread."},
        {"min_pct", "number", "Leave out nodes under this percent of the root. Default 0.5."},
        {"depth", "number", "Levels below the root. Default 64."}}},
      {"threads", "Every thread of the client: name, entry function, CPU use over the last second and in total, priority, and whether it is being sampled.", {}},
      {"network",
       "The connection: the game's own ping (round trip of its time-sync packet), Windows' TCP round trip and retransmissions, "
       "traffic rates, and per packet (rodecomp's name and id) the count, bytes and time the game spent handling it (received) or count and bytes (sent).",
       {kSeconds, {"limit", "number", "Packet ids to return per table. Default 20."}}},
      {"windows",
       "What the interface costs, by kind of window, per drawn frame: how often it repaints (paints_per_frame; 1 means "
       "every frame for one window), the time its update takes without the windows inside it, how often its surface is "
       "uploaded to a texture and for how long, and how often that texture had to be created first. `in` is the top-level "
       "window a control belongs to. Sorted by cost. Counted per second, so a span is widened to whole seconds; at most "
       "the last 30 s, default 5.",
       {kSeconds, kFrom, kTo, {"limit", "number", "Kinds of window to return. Default 25."}}},
      {"now", "PerfMonitor's clock now, t_s seconds: mark it before and after an action and pass them as from_s and to_s.", {}},
      {"set_sample_rate",
       "Changes how often the main thread's stack is sampled, at once and without a restart (0 stops). With seconds, the "
       "rate returns to the SampleRate setting by itself afterwards. Returns the rate in use, the setting, the rate achieved "
       "over the last second and whether a high-resolution timer is used (needed above about 64 per second).",
       {{"hz", "number", "Samples per second, 0 to 4000."},
        {"render_hz", "number", "DX12 render thread samples per second, capped at hz. Zero or omitted: normal background cadence."},
        {"worker_hz", "number", "DX12 worker samples per second, capped at hz. Zero uses background cadence."},
        {"seconds", "number", "Return to the setting after this many seconds. Default: stay."}},
       true},
      {"set_zones",
       "Which parts of the frame are timed, from now on. basic (the default): the frame's own parts, cheap enough to leave "
       "on. fine: also the parts inside them that grow with a crowd (actor and effect update and drawing, particles, "
       "sprites, models, ground, text measuring); tens of thousands of calls a frame in a crowd, about 20 ns each, so turn "
       "it on only to see where a crowd's frame goes. perf_summary's measuring_cost shows what it costs.",
       {{"detail", "string", "\"basic\" or \"fine\"."}},
       true},
      {"trigger_set",
       "Arms a named trigger: a condition checked on every frame the game draws. On the first frame that matches it fires and "
       "keeps that frame, before_frames frames before it and after_frames after it, with the main thread's stack samples taken "
       "during them; perf_captures shows them afterwards. Nothing pauses the game, and no capture needs to be running "
       "beforehand. Setting an existing name replaces it. Condition: comparisons `<value> <op> <number>` (op > >= < <= == != "
       "or `<value> changed`) joined by and, or, not, parentheses. Values: frame_ms work_ms gap_ms median_ms frame_x_median "
       "fps rendered actors objects items skills actors_delta objects_delta items_delta skills_delta packets_in packets_out "
       "bytes_in bytes_out primitives message message_ms messages private_mb address_used_mb free_address_mb, "
       "zone_ms(\"Zone\") zone_total_ms(\"Zone\") zone_calls(\"Zone\") with a zone name from perf_summary, "
       "slow_load_ms(\"part of a file name\") and slow_packet_ms(\"PACKET_NAME\" or id) (resource loads and packet handlers "
       "of 1 ms or more in the frame; no argument for any), map_load_ms. Examples: `frame_x_median >= 2.5 and frame_ms >= 8`; "
       "`zone_ms(\"Actors\") > 5`; `actors_delta >= 50`; `slow_packet_ms(\"ZC_NOTIFY_STANDENTRY\") > 2`; "
       "`address_used_mb > 2500`. when may also be JSON: {\"all\": [...]} or {\"any\": [...]} of such texts.",
       {{"name", "string", "The trigger's name."},
        {"when", "string", "The condition, as above."},
        {"before_frames", "number", "Frames kept before the one that matched, 0 to 300. Default 2."},
        {"after_frames", "number", "Frames kept after it, 0 to 300. Default 2."},
        {"cooldown_s", "number", "After firing, ignore matches for this many seconds. Default 0."},
        {"max_fires", "number", "Stop firing after this many captures. Default 0: no limit."},
        {"hz", "number", "Sample the main thread at least this often while the trigger is armed (0 to 4000), so its captures have "
                         "stacks to show. Default 0: the current rate."}},
       true},
      {"trigger", "Shortcut for the slow-frame trigger, named slow: fires on every frame of at least min_ms, or by default of at least 2.5 times the median frame and 8 ms, keeping that frame alone. min_ms 0 clears it.",
       {{"min_ms", "number", "Frames at least this long fire. Default: 2.5 times the median and at least 8 ms. 0: clear."},
        {"keep", "number", "Stop after this many slow frames. Default 0: no limit."},
        {"hz", "number", "Sample at least this often while armed. Default 0: the current rate."}},
       true},
      {"trigger_list", "The armed triggers with their settings and how often each fired, the captures waiting for their after_frames, and the memory the kept captures use.", {}},
      {"trigger_clear", "Disarms a trigger by name, or all of them. Captures already kept stay.", {{"name", "string", "Default: every trigger."}}, true},
      {"captures",
       "The captures the triggers kept, worst first (by the frame that matched): when, the trigger and condition, each "
       "comparison with its value in that frame, and its frames (frame 0 matched, negative before, positive after) with time, "
       "actors, top zones with calls, slowest window message, samples and, for frame 0 (or every frame with frames: \"all\"), "
       "the top self functions and the heaviest call paths. samples_complete is false when some samples were already gone.",
       {{"trigger", "string", "Only this trigger's captures. Default: all."},
        kFrom,
        kTo,
        {"limit", "number", "Captures to return. Default 10."},
        {"top", "number", "Functions and paths per frame. Default 5."},
        {"frames", "string", "\"all\" for functions and paths in every frame. Default: frame 0 only."}}},
      {"capture_detail",
       "The full call tree (flame graph) of one kept capture, or of one of its frames.",
       {{"id", "number", "The capture's id from perf_captures."},
        {"frame", "number", "One frame of it: 0 matched, negative before, positive after. Default: all its frames."},
        {"focus", "string", "Function name to root the tree at."},
        {"min_pct", "number", "Leave out nodes under this percent of the root. Default 0.5."},
        {"depth", "number", "Levels below the root. Default 64."}}},
      {"capture",
       "A burst of samples: raises the sample rate, records for `seconds`, returns to the setting, and answers "
       "{from_s, to_s, samples, sample_rate_hz} once done. Pass from_s and to_s to perf_hotspots, perf_flamegraph, "
       "perf_frames or perf_hitches to see exactly that span. The game does not wait for it.",
       {{"seconds", "number", "How long to record, 0.05 to 30. Default 1."},
        {"hz", "number", "Samples per second, 1 to 4000. Default 4000."}},
       true},
    };

    constexpr const char* kInstructions =
      "Live performance data of a running Ragnarok Online client (rodecomp plugin build). Call perf_summary first, then "
      "perf_hitches for stutter or perf_hotspots and perf_flamegraph for where time goes. Function names are those of the "
      "rodecomp source tree. Times are milliseconds unless a field name says otherwise; t_s and now_s are seconds since the "
      "client started. To measure one action exactly: perf_now before it, perf_capture right after it (or perf_now again), "
      "then the reports with from_s and to_s. To catch something that happens now and then (a slow frame, a jump in actors, "
      "a slow packet), arm perf_trigger_set (or perf_trigger for slow frames) and read perf_captures after it happened.";

    bool SendAll(SOCKET socket, const char* data, std::size_t size) {
      while (size > 0) {
        const int sent = send(socket, data, static_cast<int>(std::min<std::size_t>(size, 1 << 20)), 0);
        if (sent <= 0) {
          return false;
        }
        data += sent;
        size -= sent;
      }
      return true;
    }

    void Respond(SOCKET socket, const char* status, const char* type, std::string_view body, const char* extra = "") {
      char head[320];
      const int length = std::snprintf(head, sizeof(head),
                                       "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                                       "X-Content-Type-Options: nosniff\r\n%sConnection: close\r\n\r\n",
                                       status, type, body.size(), extra);
      if (SendAll(socket, head, length)) {
        SendAll(socket, body.data(), body.size());
      }
    }

    void RespondJson(SOCKET socket, const char* status, const Json& json) {
      std::string body;
      json.dump(body);
      Respond(socket, status, "application/json", body);
    }

    Json ErrorJson(const char* message) {
      Json json(jsoncons::json_object_arg);
      json.insert_or_assign("error", message);
      return json;
    }

    // The value of header `name` (lower case) in `head`, trimmed; empty when absent.
    std::string_view Header(std::string_view head, std::string_view name) {
      for (std::size_t line = head.find("\r\n"); line != std::string_view::npos; line = head.find("\r\n", line + 2)) {
        const std::size_t begin = line + 2;
        if (head.size() - begin <= name.size() || head[begin + name.size()] != ':') {
          continue;
        }
        bool same = true;
        for (std::size_t index = 0; index < name.size() && same; ++index) {
          same = std::tolower(static_cast<unsigned char>(head[begin + index])) == name[index];
        }
        if (same) {
          std::string_view value = head.substr(begin + name.size() + 1, head.find("\r\n", begin) - begin - name.size() - 1);
          while (!value.empty() && value.front() == ' ') {
            value.remove_prefix(1);
          }
          while (!value.empty() && value.back() == ' ') {
            value.remove_suffix(1);
          }
          return value;
        }
      }
      return {};
    }

    // "127.0.0.1:<port>" or "localhost:<port>": a page of another site reaches this server only under another name
    // (DNS rebinding) or with another Origin.
    bool IsLocalAuthority(std::string_view authority) {
      char expected[2][32];
      const int port = g_port.load(std::memory_order_relaxed);
      std::snprintf(expected[0], sizeof(expected[0]), "127.0.0.1:%d", port);
      std::snprintf(expected[1], sizeof(expected[1]), "localhost:%d", port);
      return authority == expected[0] || authority == expected[1];
    }

    std::string Decode(std::string_view text) {
      std::string out;
      for (std::size_t index = 0; index < text.size(); ++index) {
        if (text[index] == '%' && index + 2 < text.size() && std::isxdigit(static_cast<unsigned char>(text[index + 1])) &&
            std::isxdigit(static_cast<unsigned char>(text[index + 2]))) {
          const char hex[3] = {text[index + 1], text[index + 2], '\0'};
          out += static_cast<char>(std::strtol(hex, nullptr, 16));
          index += 2;
        } else {
          out += text[index] == '+' ? ' ' : text[index];
        }
      }
      return out;
    }

    Json QueryParameters(std::string_view query) {
      Json parameters(jsoncons::json_object_arg);
      while (!query.empty()) {
        const std::string_view pair = query.substr(0, query.find('&'));
        query.remove_prefix(std::min(query.size(), pair.size() + 1));
        const std::size_t equals = pair.find('=');
        if (equals != std::string_view::npos && equals > 0) {
          parameters.insert_or_assign(Decode(pair.substr(0, equals)), Decode(pair.substr(equals + 1)));
        }
      }
      return parameters;
    }

    std::string_view Dashboard() {
      static std::string_view page;
      if (page.empty()) {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&Dashboard), &self);
        if (const HRSRC resource = FindResourceW(self, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(10) /* RT_RCDATA */)) {
          if (const HGLOBAL data = LoadResource(self, resource)) {
            page = std::string_view(static_cast<const char*>(LockResource(data)), SizeofResource(self, resource));
          }
        }
      }
      return page;
    }

    Json ToolList() {
      Json tools(jsoncons::json_array_arg);
      for (const Tool& tool : kTools) {
        Json properties(jsoncons::json_object_arg);
        for (const Parameter& parameter : tool.parameters) {
          if (parameter.name == nullptr) {
            break;
          }
          Json property(jsoncons::json_object_arg);
          property.insert_or_assign("type", parameter.type);
          property.insert_or_assign("description", parameter.description);
          properties.insert_or_assign(parameter.name, std::move(property));
        }
        Json schema(jsoncons::json_object_arg);
        schema.insert_or_assign("type", "object");
        schema.insert_or_assign("properties", std::move(properties));
        Json annotations(jsoncons::json_object_arg);
        annotations.insert_or_assign("readOnlyHint", !tool.changes);
        Json json(jsoncons::json_object_arg);
        json.insert_or_assign("name", std::string("perf_") + tool.report);
        json.insert_or_assign("description", tool.description);
        json.insert_or_assign("inputSchema", std::move(schema));
        json.insert_or_assign("annotations", std::move(annotations));
        tools.push_back(std::move(json));
      }
      return tools;
    }

    Json CallTool(const Json& parameters) {
      const std::string name = parameters.get_value_or<std::string>("name", "");
      const Json arguments = parameters.contains("arguments") ? parameters.at("arguments") : Json(jsoncons::json_object_arg);
      std::string text;
      bool failed = false;
      try {
        if (name.rfind("perf_", 0) != 0) {
          throw std::invalid_argument("no tool named " + name);
        }
        Report(name.substr(5), arguments).dump(text);
      } catch (const std::exception& error) {
        text = error.what();
        failed = true;
      }
      Json block(jsoncons::json_object_arg);
      block.insert_or_assign("type", "text");
      block.insert_or_assign("text", std::move(text));
      Json content(jsoncons::json_array_arg);
      content.push_back(std::move(block));
      Json result(jsoncons::json_object_arg);
      result.insert_or_assign("content", std::move(content));
      if (failed) {
        result.insert_or_assign("isError", true);
      }
      return result;
    }

    void Mcp(SOCKET socket, const std::string& body) {
      Json reply(jsoncons::json_object_arg);
      reply.insert_or_assign("jsonrpc", "2.0");
      Json request;
      try {
        request = Json::parse(body);
      } catch (const std::exception&) {
        request = Json::null();
      }
      const auto fail = [&](int code, const char* message) {
        Json error(jsoncons::json_object_arg);
        error.insert_or_assign("code", code);
        error.insert_or_assign("message", message);
        reply.insert_or_assign("error", std::move(error));
        RespondJson(socket, "200 OK", reply);
      };
      if (!request.is_object() || !request.contains("method") || !request.at("method").is_string()) {
        reply.insert_or_assign("id", Json::null());
        // A response or anything else a client posts that is not a request needs no answer.
        if (request.is_object() && (request.contains("result") || request.contains("error"))) {
          Respond(socket, "202 Accepted", "application/json", "");
        } else {
          fail(request.is_null() ? -32700 : -32600, request.is_null() ? "Parse error" : "Invalid Request");
        }
        return;
      }
      const std::string method = request.at("method").as<std::string>();
      if (!request.contains("id")) {
        Respond(socket, "202 Accepted", "application/json", "");  // a notification
        return;
      }
      reply.insert_or_assign("id", request.at("id"));
      const Json parameters = request.contains("params") && request.at("params").is_object() ? request.at("params") : Json(jsoncons::json_object_arg);
      Json result(jsoncons::json_object_arg);
      if (method == "initialize") {
        // The client's version when this server speaks it, else the newest one it does.
        std::string version = parameters.get_value_or<std::string>("protocolVersion", "");
        if (version != "2024-11-05" && version != "2025-03-26" && version != "2025-06-18") {
          version = "2025-06-18";
        }
        Json capabilities(jsoncons::json_object_arg);
        capabilities.insert_or_assign("tools", Json(jsoncons::json_object_arg));
        Json info(jsoncons::json_object_arg);
        info.insert_or_assign("name", "PerfMonitor");
        info.insert_or_assign("version", g_version);
        result.insert_or_assign("protocolVersion", version);
        result.insert_or_assign("capabilities", std::move(capabilities));
        result.insert_or_assign("serverInfo", std::move(info));
        result.insert_or_assign("instructions", kInstructions);
      } else if (method == "tools/list") {
        result.insert_or_assign("tools", ToolList());
      } else if (method == "tools/call") {
        result = CallTool(parameters);
      } else if (method != "ping") {
        fail(-32601, "Method not found");
        return;
      }
      reply.insert_or_assign("result", std::move(result));
      RespondJson(socket, "200 OK", reply);
    }

    void Serve(SOCKET socket) {
      constexpr std::size_t limit = 1 << 20;
      std::string request;
      std::size_t headEnd = std::string::npos;
      std::size_t bodySize = 0;
      char buffer[8192];
      for (;;) {
        if (headEnd == std::string::npos) {
          headEnd = request.find("\r\n\r\n");
          if (headEnd != std::string::npos) {
            const std::string_view length = Header(std::string_view(request).substr(0, headEnd + 2), "content-length");
            bodySize = length.empty() ? 0 : std::strtoul(std::string(length).c_str(), nullptr, 10);
          }
        }
        if (headEnd != std::string::npos && request.size() >= headEnd + 4 + bodySize) {
          break;
        }
        if (request.size() > limit || bodySize > limit) {
          Respond(socket, "413 Payload Too Large", "text/plain", "");
          return;
        }
        const int received = recv(socket, buffer, sizeof(buffer), 0);
        if (received <= 0) {
          return;
        }
        request.append(buffer, received);
      }
      const std::string_view head = std::string_view(request).substr(0, headEnd + 2);
      const std::string_view line = head.substr(0, head.find("\r\n"));
      const std::size_t space = line.find(' ');
      const std::size_t space2 = line.find(' ', space + 1);
      if (space == std::string_view::npos || space2 == std::string_view::npos) {
        Respond(socket, "400 Bad Request", "text/plain", "");
        return;
      }
      const std::string_view method = line.substr(0, space);
      const std::string_view target = line.substr(space + 1, space2 - space - 1);
      const std::string_view path = target.substr(0, target.find('?'));
      const std::string_view query = path.size() < target.size() ? target.substr(path.size() + 1) : std::string_view();

      std::string_view origin = Header(head, "origin");
      if (origin.rfind("http://", 0) == 0) {
        origin.remove_prefix(7);
      }
      if (!IsLocalAuthority(Header(head, "host")) || (!origin.empty() && !IsLocalAuthority(origin))) {
        Respond(socket, "403 Forbidden", "text/plain", "PerfMonitor answers this computer only.");
        return;
      }

      if (path == "/mcp") {
        if (method == "POST") {
          Mcp(socket, request.substr(headEnd + 4, bodySize));
        } else {
          Respond(socket, "405 Method Not Allowed", "text/plain", "", "Allow: POST\r\n");
        }
      } else if (method != "GET") {
        Respond(socket, "405 Method Not Allowed", "text/plain", "", "Allow: GET\r\n");
      } else if (path == "/") {
        Respond(socket, "200 OK", "text/html; charset=utf-8", Dashboard());
      } else if (path.rfind("/api/", 0) == 0) {
        try {
          RespondJson(socket, "200 OK", Report(std::string(path.substr(5)), QueryParameters(query)));
        } catch (const std::invalid_argument& error) {
          RespondJson(socket, "400 Bad Request", ErrorJson(error.what()));
        } catch (const std::exception& error) {
          RespondJson(socket, "503 Service Unavailable", ErrorJson(error.what()));
        }
      } else {
        Respond(socket, "404 Not Found", "text/plain", "");
      }
    }

    DWORD WINAPI ServerThread(void*) {
      AdoptThread("PerfMonitor server");
      for (;;) {
        const SOCKET socket = accept(g_listener, nullptr, nullptr);
        if (socket == INVALID_SOCKET) {
          Sleep(50);
          continue;
        }
        // One request per connection, answered in turn: a client that stalls is dropped after two seconds.
        const DWORD timeout = 2000;
        setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        try {
          Serve(socket);
        } catch (const std::exception&) {
        }
        shutdown(socket, SD_SEND);
        closesocket(socket);
      }
    }
  }

  bool StartServer(int port, const RoHostApi* host, const char* plugin, const char* version) {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
      host->Log("%s: Winsock did not start, nothing can connect to the monitor", plugin);
      return false;
    }
    g_version = version;
    for (int attempt = 0; attempt < 10; ++attempt) {
      const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
      if (listener == INVALID_SOCKET) {
        break;
      }
      // Not SO_REUSEADDR: on Windows it would let this bind take a port another program is listening on.
      sockaddr_in address = {};
      address.sin_family = AF_INET;
      address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      address.sin_port = htons(static_cast<u_short>(port + attempt));
      if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 && listen(listener, 16) == 0) {
        g_listener = listener;
        g_port.store(port + attempt);
        break;
      }
      closesocket(listener);
    }
    if (g_listener == INVALID_SOCKET) {
      host->Log("%s: no free port from %d to %d, nothing can connect to the monitor", plugin, port, port + 9);
      return false;
    }
    host->Log("%s: dashboard at http://127.0.0.1:%d/ and MCP server at http://127.0.0.1:%d/mcp", plugin, g_port.load(), g_port.load());
    if (const HANDLE thread = CreateThread(nullptr, 0, &ServerThread, nullptr, 0, nullptr)) {
      CloseHandle(thread);
    }
    return true;
  }
}

extern "C" PERFMONITOR_API int PerfMonitor_Port() {
  return perf::g_port.load(std::memory_order_relaxed);
}
