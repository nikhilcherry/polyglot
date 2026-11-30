// Host unit tests for the inbound pipeline (decode + own-ID check + duplicate filter).
#include <unity.h>

#include "link/receive_pipeline.h"
#include "protocol/codec.h"

using namespace drivelink;
using namespace drivelink::link;

namespace {

constexpr uint32_t SELF = 0xC1E2B358;
constexpr uint32_t PEER = 0xC1E2B70C;

size_t makePing(uint32_t sender, uint16_t seq, uint32_t ts, uint8_t* buf) {
  protocol::Packet p;
  p.header.type = protocol::MessageType::Ping;
  p.header.senderId = sender;
  p.header.seq = seq;
  p.header.timestampMs = ts;
  return protocol::encode(p, buf, protocol::MAX_PACKET_SIZE);
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_valid_packet_accepted_then_duplicate_rejected() {
  ReceivePipeline rx(SELF);
  uint8_t buf[protocol::MAX_PACKET_SIZE];
  protocol::Packet pkt;
  const size_t n = makePing(PEER, 42, 1000, buf);

  RxResult r = rx.process(buf, n, 5000, pkt);
  TEST_ASSERT_EQUAL(RxOutcome::Accepted, r.outcome);
  TEST_ASSERT_EQUAL_HEX32(PEER, pkt.header.senderId);

  r = rx.process(buf, n, 5100, pkt);
  TEST_ASSERT_EQUAL(RxOutcome::Rejected, r.outcome);
  TEST_ASSERT_EQUAL(SeqVerdict::Duplicate, r.seqVerdict);
  TEST_ASSERT_EQUAL_UINT32(1, rx.stats().accepted);
  TEST_ASSERT_EQUAL_UINT32(1, rx.stats().duplicates);
}

void test_malformed_frames_counted_by_reason() {
  ReceivePipeline rx(SELF);
  uint8_t buf[protocol::MAX_PACKET_SIZE];
  protocol::Packet pkt;
  const size_t n = makePing(PEER, 1, 1000, buf);

  TEST_ASSERT_EQUAL(RxOutcome::Malformed, rx.process(buf, n - 1, 0, pkt).outcome);
  buf[0] = 0x00;
  const RxResult r = rx.process(buf, n, 0, pkt);
  TEST_ASSERT_EQUAL(RxOutcome::Malformed, r.outcome);
  TEST_ASSERT_EQUAL(protocol::DecodeResult::BadMagic, r.decodeResult);

  const RxStats& s = rx.stats();
  TEST_ASSERT_EQUAL_UINT32(2, s.malformed);
  TEST_ASSERT_EQUAL_UINT32(1, s.malformedByReason[static_cast<size_t>(protocol::DecodeResult::BadMagic)]);
  TEST_ASSERT_EQUAL_UINT32(0, s.accepted);
}

void test_own_packets_never_accepted() {
  ReceivePipeline rx(SELF);
  uint8_t buf[protocol::MAX_PACKET_SIZE];
  protocol::Packet pkt;
  const size_t n = makePing(SELF, 1, 1000, buf);
  TEST_ASSERT_EQUAL(RxOutcome::OwnPacket, rx.process(buf, n, 0, pkt).outcome);
  TEST_ASSERT_EQUAL_UINT32(1, rx.stats().ownPackets);
}

void test_sender_restart_is_accepted_and_counted() {
  ReceivePipeline rx(SELF);
  uint8_t buf[protocol::MAX_PACKET_SIZE];
  protocol::Packet pkt;
  rx.process(buf, makePing(PEER, 9000, 600000, buf), 1000, pkt);
  const RxResult r = rx.process(buf, makePing(PEER, 100, 800, buf), 3000, pkt);
  TEST_ASSERT_EQUAL(RxOutcome::Accepted, r.outcome);
  TEST_ASSERT_EQUAL(SeqVerdict::SenderRestarted, r.seqVerdict);
  TEST_ASSERT_EQUAL_UINT32(1, rx.stats().senderRestarts);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_valid_packet_accepted_then_duplicate_rejected);
  RUN_TEST(test_malformed_frames_counted_by_reason);
  RUN_TEST(test_own_packets_never_accepted);
  RUN_TEST(test_sender_restart_is_accepted_and_counted);
  return UNITY_END();
}
