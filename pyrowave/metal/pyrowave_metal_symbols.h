// Keeps upstream's native Metal PyroWave port (pyrowave/metal) from colliding
// with the Vulkan library linked into the same macOS binary.
//
// Both libraries implement the same C entry points (pyrowave_decoder_create, ...)
// with different signatures, and both define C++ types such as
// PyroWave::BitstreamParser and pyrowave_decoder_opaque. Static linking would
// either fail on duplicate symbols or, worse, silently merge inline members of
// different classes that share a name. pyrowave-metal.pro force-includes this
// header into every Metal port source, and the app includes it before
// <pyrowave_metal.h>, so the Metal port's symbols get distinct names
// (pyrowave_mtl_*, PyroWaveMetal::, pyrowave_mtl_*_opaque).
//
// Never include this and <pyrowave.h> in the same translation unit: the two C
// APIs also share type and enum names.
#ifndef PYROWAVE_METAL_SYMBOLS_H
#define PYROWAVE_METAL_SYMBOLS_H

#define PyroWave PyroWaveMetal
#define pyrowave_device_opaque pyrowave_mtl_device_opaque
#define pyrowave_decoder_opaque pyrowave_mtl_decoder_opaque
#define pyrowave_encoder_opaque pyrowave_mtl_encoder_opaque

#define pyrowave_create_default_device pyrowave_mtl_create_default_device
#define pyrowave_decoder_clear pyrowave_mtl_decoder_clear
#define pyrowave_decoder_create pyrowave_mtl_decoder_create
#define pyrowave_decoder_decode_gpu_buffer pyrowave_mtl_decoder_decode_gpu_buffer
#define pyrowave_decoder_decode_is_ready pyrowave_mtl_decoder_decode_is_ready
#define pyrowave_decoder_decode_is_ready_with_sideband pyrowave_mtl_decoder_decode_is_ready_with_sideband
#define pyrowave_decoder_destroy pyrowave_mtl_decoder_destroy
#define pyrowave_decoder_push_packet pyrowave_mtl_decoder_push_packet
#define pyrowave_device_create pyrowave_mtl_device_create
#define pyrowave_device_destroy pyrowave_mtl_device_destroy
#define pyrowave_device_is_supported pyrowave_mtl_device_is_supported
#define pyrowave_encoder_compute_block_active_words pyrowave_mtl_encoder_compute_block_active_words
#define pyrowave_encoder_compute_num_critical_packets pyrowave_mtl_encoder_compute_num_critical_packets
#define pyrowave_encoder_compute_num_packets pyrowave_mtl_encoder_compute_num_packets
#define pyrowave_encoder_compute_num_packets_with_padding pyrowave_mtl_encoder_compute_num_packets_with_padding
#define pyrowave_encoder_create pyrowave_mtl_encoder_create
#define pyrowave_encoder_destroy pyrowave_mtl_encoder_destroy
#define pyrowave_encoder_encode_cpu_synchronous pyrowave_mtl_encoder_encode_cpu_synchronous
#define pyrowave_encoder_encode_gpu_synchronous pyrowave_mtl_encoder_encode_gpu_synchronous
#define pyrowave_encoder_get_mapped_raw_bitstream pyrowave_mtl_encoder_get_mapped_raw_bitstream
#define pyrowave_encoder_get_num_active_blocks pyrowave_mtl_encoder_get_num_active_blocks
#define pyrowave_encoder_packetize pyrowave_mtl_encoder_packetize
#define pyrowave_encoder_packetize_with_padding pyrowave_mtl_encoder_packetize_with_padding
#define pyrowave_get_api_version pyrowave_mtl_get_api_version
#define pyrowave_result_to_string pyrowave_mtl_result_to_string

// Entry points that only newer upstream revisions of the Metal port declare
// (API 1.0), so the header also covers a later refresh of the vendored tree.
#define pyrowave_device_report_performance_stats pyrowave_mtl_device_report_performance_stats
#define pyrowave_encoder_encode_cpu pyrowave_mtl_encoder_encode_cpu
#define pyrowave_encoder_encode_gpu pyrowave_mtl_encoder_encode_gpu

#endif
