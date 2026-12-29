#pragma once

#include <obs-module.h>
#include <util/darray.h>

/* Keep CBR filler out of the replay history. The file output, live tail
 * and size limit always see the original packet, including its padding. */
struct replay_packet {
	struct encoder_packet packet;
	size_t full_size;
};
typedef DARRAY(struct replay_packet) replay_packets_t;

static inline size_t replay_prefix_size(const uint8_t *data, size_t size)
{
	if (!data || size < 1026 || data[size - 1] != 0x80 ||
	    data[size - 2] != 0xff)
		return size;

	size_t prefix = size - 1;
	while (prefix && data[prefix - 1] == 0xff)
		--prefix;

	/* H.264 filler NAL. Bound the extra copy, including at save time. */
	if (!prefix || data[prefix - 1] != 0x0c || prefix > 4096 ||
	    size - prefix < 1025)
		return size;
	return prefix;
}

/* Ordinary packets share a libobs reference. Only short prefixes are
 * privately owned. A save takes its own copy so eviction can run in parallel. */
static inline void replay_packet_copy(struct replay_packet *dst,
				      struct encoder_packet *src,
				      size_t prefix, size_t full_size)
{
	dst->full_size = full_size;
	if (prefix == full_size) {
		obs_encoder_packet_ref(&dst->packet, src);
	} else {
		dst->packet = *src;
		dst->packet.size = prefix;
		dst->packet.data = (uint8_t *)bmemdup(src->data, prefix);
	}
}

static inline void replay_packet_release(struct replay_packet *stored)
{
	if (stored->packet.size == stored->full_size) {
		obs_encoder_packet_release(&stored->packet);
	} else {
		bfree(stored->packet.data);
		stored->packet.data = NULL;
	}
	stored->full_size = stored->packet.size = 0;
}

static inline void replay_packets_free(replay_packets_t *packets)
{
	for (size_t i = 0; i < packets->num; i++)
		replay_packet_release(&packets->array[i]);
	da_free(*packets);
}

static inline void replay_restore_packet(const struct replay_packet *stored,
					  struct encoder_packet *out,
					  uint8_t *scratch)
{
	*out = stored->packet;
	if (out->size == stored->full_size)
		return;

	memcpy(scratch, out->data, out->size);
	memset(scratch + out->size, 0xff, stored->full_size - out->size - 1);
	scratch[stored->full_size - 1] = 0x80;
	out->data = scratch;
	out->size = stored->full_size;
}
