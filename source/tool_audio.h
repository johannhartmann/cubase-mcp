// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "text_case.h"
#include "tools.h"
#include "audio_analysis.h"
#include "time_map.h"
#include "listening.h"
#include <filesystem>
#include <optional>
#include <set>
namespace CubaseMcp::Tools {
using json = nlohmann::json;
namespace P = CubaseMcp::ProjectApi;
struct ExecutionContext {
    CallContext* call = nullptr;
    int stage = 0, stages = 1;
    std::vector<std::string> rendered;
    std::vector<json> media;
    bool contentOnly = false;
};
ExecutionContext& executionContext ();
struct Cancelled : std::runtime_error
{
	Cancelled () : std::runtime_error (executionContext ().call && executionContext ().call->accessStopped
	    ? "stopped: MCP for Cubase was paused or this client's access was revoked" : "cancelled") {}
};
struct Render
{
	std::string file, format;
	double from = 0, to = 0; // project seconds
	nlohmann::json tracks;   // the tracks heard, when not the whole mix
	nlohmann::json excluded; // the tracks muted during render (exclude_tracks)
	std::string revision;    // fileRevision of the file in the cache (issue #62)
	int projectRate = 0, hostRate = 0, exportRate = 0;
	std::string hostSampleFormat;
	nlohmann::json warnings = nlohmann::json::array ();
	int64_t waitedForVoiceMs = 0; // waited for a sung line to be synthesized first
};
struct TrackSegments
{
	std::vector<Audio::SegmentStats> stats;
	std::vector<std::vector<double>> bands; // [segment][band] in the order of 'bandNames'
	std::vector<std::string> bandNames;
};
json cubase (json payload, double timeout = 30.0);
P::TimeMap timeMap ();
json checked (json r);
double num (const json& v, double def);
using CubaseMcp::Text::lower;
void hintIfLoading (json& out);
int64_t waitForSungLine ();
bool hasSungLine ();
json findTrack (const json& ref, const P::TimeMap& tm);
json renderArrangerChain (const json& a);
json compareReference (const json& a);
std::string seconds (double s);
std::string nowIso ();
std::string utf8Prefix (const std::string& s, size_t n);
void throwIfCancelled ();
long long steadyNowMs ();
std::filesystem::path renderCache ();
std::string outputFolderRefusal (const std::filesystem::path& folder, const char* arg);
void removeRender (const std::string& file);
std::string moveToRenderCache (const std::string& rendered);
Render renderMix (const json& a, const P::TimeMap& tm, const std::string& format);
std::vector<Audio::Segment> barSegments (const P::TimeMap& tm, double from, double to);
json compareTracks (const json& a, const std::vector<Audio::Segment>* segs = nullptr, std::vector<TrackSegments>* perTrackSegs = nullptr);
std::string fileRevision (const std::string& path);
double round3 (double v);
void writeRenderMeta (Render& r, const P::TimeMap& tm);
std::string cachedRender (const json& v, const char* what);
std::string canonicalTracks (const json& t);
Listening::BaselineKey stateKey (const P::TimeMap& tm, double from, double to, const json& tracks);
json loadBaselines ();
void storeBaseline (const json& record);
json baselineRecord (const std::string& source, bool bound, const Listening::BaselineKey& key, const json& rangeLabel,
                            const json& variation, const json& files);
std::timed_mutex& exportMutex ();
std::mutex& baselineMutex ();
TransportClaims& transportClaims ();
}
