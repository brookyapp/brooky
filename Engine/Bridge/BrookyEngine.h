// BrookyEngine.h — the engine as a plain C interface, for the app.
//
// Swift imports this header (see module.modulemap); behind it is the C++
// Session. It is deliberately small: list devices, check the driver, build a
// session from inputs, strips and a monitor device, start and stop it, change
// strips while it runs, and read meters and status.
//
// Threads: call everything from one thread, the app's main thread. The engine
// does its audio work on the devices' own IO threads; nothing here waits for
// them. Text is UTF-8. Channels count from 0.

#ifndef BROOKY_ENGINE_H
#define BROOKY_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AM_TEXT_SIZE 256

// ---- Devices and the driver ------------------------------------------------

typedef struct {
    char        uid[AM_TEXT_SIZE];
    char        name[AM_TEXT_SIZE];
    uint32_t    input_channels;
    uint32_t    output_channels;
    double      sample_rate;
    uint32_t    transport;          // kAudioDeviceTransportType…
    bool        is_mixer_output;    // "Brooky Out", the driver's own input: never an input to the mix
} am_device;

// Writes up to `capacity` devices and returns how many there are, which can
// be more. The driver's hidden sink is not listed.
uint32_t am_list_devices(am_device* devices, uint32_t capacity);

// "built-in", "USB", "virtual", …
const char* am_transport_name(uint32_t transport);

typedef enum {
    AM_DRIVER_MISSING = 0,      // the virtual device is not there
    AM_DRIVER_CURRENT = 1,      // the version this app was built with
    AM_DRIVER_DIFFERENT = 2,    // an older (or newer) build; the engine still works with it
} am_driver_state;

// `version` receives what the loaded driver reports; empty for drivers that
// predate the version property, and when it is missing.
am_driver_state am_driver_status(char* version, size_t size);
const char* am_build_driver_version(void);
const char* am_driver_bundle_id(void);      // the driver the app ships and installs
const char* am_virtual_input_name(void);    // "Brooky Out"
const char* am_virtual_input_uid(void);
const char* am_sink_uid(void);              // the hidden sink; usable as a silent monitor for tests

// ---- A session ---------------------------------------------------------------

typedef enum { AM_STRIP_MONO = 0, AM_STRIP_STEREO = 1 } am_strip_kind;

typedef struct {
    uint32_t        input;          // index into the session's inputs
    am_strip_kind   kind;
    uint32_t        left;           // a mono strip's only channel
    uint32_t        right;          // a stereo strip's right side
    float           gain_db;
    float           pan;            // -1 … 1; balance for a stereo strip
    bool            mute;
    bool            send;           // in what apps record
    float           send_db;
    bool            monitor;        // in the monitor mix
    float           monitor_db;
} am_strip;

typedef enum { AM_INPUT_DEVICE = 0, AM_INPUT_TEST_TONE = 1 } am_input_kind;

typedef struct {
    am_input_kind   kind;
    const char*     device_uid;     // AM_INPUT_DEVICE
    double          test_rate;      // AM_INPUT_TEST_TONE: the pretend device's rate
} am_input;

typedef struct {
    const am_input* inputs;
    uint32_t        input_count;
    const am_strip* strips;         // they get ids 0, 1, … in this order
    uint32_t        strip_count;
    const char*     monitor_uid;    // null or empty: no monitoring
    uint32_t        buffer_frames;  // 0: the default, 256
} am_session_desc;

typedef struct am_session am_session;

// Null on failure, with a message for the user in `error`.
am_session* am_session_create(const am_session_desc* desc, char* error, size_t error_size);
void am_session_destroy(am_session* session);

bool am_session_start(am_session* session, char* error, size_t error_size);
void am_session_stop(am_session* session);

// While running or not. Changes ramp in over 10 ms. Return -1 / false on
// failure, with a message in `error`; nothing changes then.
int32_t am_session_add_strip(am_session* session, const am_strip* strip, char* error, size_t error_size);
bool am_session_set_strip(am_session* session, uint32_t id, const am_strip* strip, char* error, size_t error_size);
void am_session_remove_strip(am_session* session, uint32_t id);

// ---- Meters and status -------------------------------------------------------

typedef enum { AM_BUS_SEND = 0, AM_BUS_MONITOR = 1 } am_bus;

uint32_t am_session_input_count(const am_session* session);
uint32_t am_session_input_channels(const am_session* session, uint32_t input);
bool     am_session_monitoring(const am_session* session);
// The rate a bus runs at: the virtual device's for Send, the monitor's for Monitor.
double   am_session_rate(const am_session* session, am_bus bus);
uint32_t am_session_buffer_frames(const am_session* session, am_bus bus);

// Highest absolute sample since the previous call, 0 … 1 and more.
float am_session_take_input_peak(am_session* session, uint32_t input, uint32_t channel);
// side: 0 left, 1 right. 0 for the Monitor bus when not monitoring.
float am_session_take_mix_peak(am_session* session, am_bus bus, uint32_t side);

typedef struct {
    bool        running;            // the input's audio is flowing into this bus
    bool        resampled;          // false: on the bus's own clock, passed through
    uint64_t    captured_frames;
    uint64_t    gaps;               // times it ran dry and went silent
    uint64_t    skips;              // times too much was waiting and some was dropped
    uint64_t    dropped_frames;     // refused because its buffer was full
    double      drift_ppm;          // its clock against the bus's, as the engine learned it
    double      hal_drift_ppm;      // the same, as the HAL measures it; 0 until known
    double      error_frames;       // off the intended cushion, last block
    double      latency_ms;         // through the engine, as intended; for Monitor the whole way in the computer
} am_input_stats;

bool am_session_input_stats(am_session* session, uint32_t input, am_bus bus, am_input_stats* stats);

// Empty while the session can go on; otherwise why it cannot (the driver went
// away). Returns the length of the text.
size_t am_session_problem(const am_session* session, char* text, size_t size);

// An input or monitor device that went away, or changed its rate, falls
// silent while the rest goes on. These say whether it is still there, and
// attach to it again once it is back with the same rate and channels; a
// false from reopen means the session has to be rebuilt for it.
bool am_session_input_present(const am_session* session, uint32_t input);
bool am_session_monitor_present(const am_session* session);
bool am_session_reopen_input(am_session* session, uint32_t input);
bool am_session_reopen_monitor(am_session* session);

#ifdef __cplusplus
}
#endif

#endif
