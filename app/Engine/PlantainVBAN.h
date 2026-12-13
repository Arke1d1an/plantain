// Internal hooks between the audio thread and the VBAN network threads.
#ifndef PLANTAIN_VBAN_H
#define PLANTAIN_VBAN_H
void vban_tx_push(int bus, const float* l, const float* r, unsigned n);
void vban_rx_pull(float* l, float* r, unsigned n);
void vban_set_engine_rate(double rate);
#endif
