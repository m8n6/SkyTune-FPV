/* Offline staging test. Only the in-memory control API, never opens USB. */
#include "internal.h"
#include <stdio.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "Failed: %s\n", #x); return 1; } } while (0)
int main(void) {
    const uint16_t ids[][2] = {{0x0e8d, 0x7961}, {0x3574, 0x6211}};
    for (int k = 0; k < 2; k++) {
        birriasdr_dev_t dev = {0};
        const struct bs_usb_id *id = bs_lookup_id(ids[k][0], ids[k][1]);
        REQUIRE(id && id->qualified && id->backend == &bs_mt7921_backend);
        atomic_init(&dev.run_state, BS_IDLE);
        REQUIRE(!pthread_mutex_init(&dev.control_mutex, NULL));
        dev.backend = id->backend;
        dev.min_frequency = id->min_frequency;
        dev.max_frequency = id->max_frequency;
        atomic_init(&dev.frequency, dev.backend->default_frequency);
        atomic_init(&dev.bandwidth, dev.backend->default_bandwidth);
        dev.rate = dev.backend->default_rate;
        dev.gain = (struct birriasdr_gain){1, 4, 0};
        atomic_init(&dev.receive_chain, 0);
        atomic_init(&dev.packet_detect_suppression, 0);
        atomic_init(&dev.channel_filter, 0);
        REQUIRE(!birriasdr_set_sample_rate(&dev, 40000000));
        REQUIRE(!birriasdr_set_center_freq(&dev, UINT64_C(5769000000)));
        REQUIRE(!birriasdr_set_tuner_gain_mode(&dev, 1));
        const struct birriasdr_gain gain = {5, 7, 0};
        REQUIRE(!birriasdr_set_gain_codes(&dev, &gain));
        REQUIRE(!birriasdr_set_packet_detect_suppression(&dev, 1));
        REQUIRE(!birriasdr_set_channel_filter(&dev, 1));
        REQUIRE(birriasdr_get_receive_chain(&dev) == 0);
        REQUIRE(birriasdr_get_sample_rate(&dev) == 40000000);
        REQUIRE(birriasdr_get_center_freq(&dev) == UINT64_C(5769000000));
        REQUIRE(birriasdr_get_tuner_bandwidth(&dev) == 40000000);
        REQUIRE(!dev.touched);
        REQUIRE(!pthread_mutex_destroy(&dev.control_mutex));
        printf("%04x:%04x staged R4, 40 MS/s, 40 MHz filter, single chain (offline only)\n",
               ids[k][0], ids[k][1]);
    }
    return 0;
}
