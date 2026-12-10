/**
 * @file tests/test_bandwidth_allocation.cpp
 * @brief F8 — the per-stream bandwidth share rule.
 *
 * The rule itself is an engine-private, header-only pure function
 * (`src/engine/src/bandwidth_allocation.hpp`).  This test is the unit
 * test the video plan asks for: it exercises the split directly, without
 * an engine, a transport or a clock — the rule is a pure function of
 * (estimate, demand list), so that is exactly how it is tested.
 *
 * The coverage below is organised around the rule's parts:
 *
 *   - the reserved stream's clamped share,
 *   - the hard floor, and the deficit the floor can cause,
 *   - the ceiling, and the rule that a ceiling above the floor wins,
 *   - the elastic pool and its proportional (Hamilton) split,
 *   - the edge cases (no estimate, zero weight, empty demand list).
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "bandwidth_allocation.hpp"

namespace {

using nimrtc::engine::detail::allocate_bandwidth;
using nimrtc::engine::detail::allocate_svc_ladder_shares;
using nimrtc::engine::detail::BandwidthAllocation;
using nimrtc::engine::detail::BandwidthDemand;
using nimrtc::engine::detail::SvcLayerInput;

/** A reserved stream (the audio): a share of the estimate, a floor and a
 *  ceiling. */
BandwidthDemand reserved(double share, std::uint32_t floor_bps,
                         std::uint32_t ceiling_bps = 0) {
    BandwidthDemand d;
    d.reserved = true;
    d.share = share;
    d.floor_bps = floor_bps;
    d.ceiling_bps = ceiling_bps;
    return d;
}

/** An elastic stream (the video): a weight in the pool split, a ceiling. */
BandwidthDemand elastic(std::uint32_t weight, std::uint32_t ceiling_bps = 0) {
    BandwidthDemand d;
    d.reserved = false;
    d.weight = weight;
    d.ceiling_bps = ceiling_bps;
    return d;
}

// ---------------------------------------------------------------------------
// No estimate
// ---------------------------------------------------------------------------

TEST(BandwidthAllocation, NoEstimateAllocatesNothing) {
    const std::vector<BandwidthDemand> demands{reserved(0.1, 48'000),
                                                elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(0, demands);

    ASSERT_EQ(out.targets.size(), demands.size());
    EXPECT_EQ(out.targets[0], 0u);
    EXPECT_EQ(out.targets[1], 0u);
    EXPECT_EQ(out.reserved_bps, 0u);
    EXPECT_EQ(out.elastic_pool_bps, 0u);
    // No estimate is not a deficit: it is the absence of an opinion.
    EXPECT_FALSE(out.deficit);
}

TEST(BandwidthAllocation, EmptyDemandListSpendsNothing) {
    const BandwidthAllocation out = allocate_bandwidth(1'000'000, {});
    EXPECT_TRUE(out.targets.empty());
    EXPECT_EQ(out.reserved_bps, 0u);
    // Nothing was reserved, so the whole estimate is left for the
    // elastic streams — and there are none, so none of it is spent.
    EXPECT_EQ(out.elastic_pool_bps, 1'000'000u);
    EXPECT_FALSE(out.deficit);
}

// ---------------------------------------------------------------------------
// The reserved stream
// ---------------------------------------------------------------------------

TEST(BandwidthAllocation, ReservedTakesItsShareFirst) {
    const std::vector<BandwidthDemand> demands{reserved(0.1, 0), elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(1'000'000, demands);

    EXPECT_EQ(out.targets[0], 100'000u);
    EXPECT_EQ(out.reserved_bps, 100'000u);
    EXPECT_EQ(out.elastic_pool_bps, 900'000u);
    EXPECT_EQ(out.targets[1], 900'000u);
    EXPECT_FALSE(out.deficit);
}

TEST(BandwidthAllocation, ReservedShareIsClampedIntoRange) {
    // A share above 1.0 must not hand out more than the estimate.
    const std::vector<BandwidthDemand> over{reserved(2.0, 0), elastic(1)};
    const BandwidthAllocation out_over = allocate_bandwidth(1'000'000, over);
    EXPECT_EQ(out_over.targets[0], 1'000'000u);
    EXPECT_EQ(out_over.elastic_pool_bps, 0u);
    EXPECT_FALSE(out_over.deficit);

    // A share below 0.0 is treated as 0.
    const std::vector<BandwidthDemand> under{reserved(-1.0, 0), elastic(1)};
    const BandwidthAllocation out_under = allocate_bandwidth(1'000'000, under);
    EXPECT_EQ(out_under.targets[0], 0u);
    EXPECT_EQ(out_under.elastic_pool_bps, 1'000'000u);
}

TEST(BandwidthAllocation, ReservedKeepsItsFloorWhenTheEstimateCollapses) {
    const std::vector<BandwidthDemand> demands{reserved(0.1, 48'000),
                                                elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(100'000, demands);

    // The share would have been 10 kbps; the floor is hard.
    EXPECT_EQ(out.targets[0], 48'000u);
    EXPECT_EQ(out.reserved_bps, 48'000u);
}

TEST(BandwidthAllocation, FloorAboveTheEstimateIsADeficit) {
    const std::vector<BandwidthDemand> demands{reserved(0.1, 48'000),
                                                elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(10'000, demands);

    EXPECT_TRUE(out.deficit);
    // The reserved stream keeps its floor even in deficit.
    EXPECT_EQ(out.targets[0], 48'000u);
    EXPECT_EQ(out.reserved_bps, 48'000u);
    // The elastic stream gets nothing: the pool is empty.
    EXPECT_EQ(out.elastic_pool_bps, 0u);
    EXPECT_EQ(out.targets[1], 0u);
}

TEST(BandwidthAllocation, ReservedCeilingBoundsTheShare) {
    const std::vector<BandwidthDemand> demands{reserved(0.5, 0, 64'000),
                                                elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(1'000'000, demands);

    EXPECT_EQ(out.targets[0], 64'000u);
    EXPECT_EQ(out.elastic_pool_bps, 936'000u);
    EXPECT_EQ(out.targets[1], 936'000u);
}

TEST(BandwidthAllocation, CeilingAboveTheFloorWins) {
    // A misconfigured demand: the floor sits above the ceiling.  The
    // ceiling is the outer bound of what the caller said it can use.
    const std::vector<BandwidthDemand> demands{reserved(0.5, 128'000, 64'000),
                                                elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(1'000'000, demands);

    EXPECT_EQ(out.targets[0], 64'000u);
}

// ---------------------------------------------------------------------------
// The elastic pool
// ---------------------------------------------------------------------------

TEST(BandwidthAllocation, ElasticPoolIsSplitByWeight) {
    const std::vector<BandwidthDemand> demands{reserved(0.1, 0), elastic(1),
                                                elastic(3)};
    const BandwidthAllocation out = allocate_bandwidth(1'000'000, demands);

    // The pool is 900 kbps, split 1:3 → 225 kbps and 675 kbps.
    EXPECT_EQ(out.targets[1], 225'000u);
    EXPECT_EQ(out.targets[2], 675'000u);
    EXPECT_EQ(out.targets[1] + out.targets[2], out.elastic_pool_bps);
}

TEST(BandwidthAllocation, SplitLosesNoBitToIntegerDivision) {
    // 10 bits over three equal weights: 3/3/3 plus one bit to the
    // stream with the largest remainder — the first one, the tie-break
    // is the stream order.
    const std::vector<BandwidthDemand> demands{elastic(1), elastic(1),
                                                elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(10, demands);

    EXPECT_EQ(out.targets[0], 4u);
    EXPECT_EQ(out.targets[1], 3u);
    EXPECT_EQ(out.targets[2], 3u);
    EXPECT_EQ(out.targets[0] + out.targets[1] + out.targets[2], 10u);
}

TEST(BandwidthAllocation, SplitIsDeterministic) {
    const std::vector<BandwidthDemand> demands{elastic(2), elastic(3),
                                                elastic(5)};
    const BandwidthAllocation a = allocate_bandwidth(1'000'003, demands);
    const BandwidthAllocation b = allocate_bandwidth(1'000'003, demands);

    EXPECT_EQ(a.targets, b.targets);
    EXPECT_EQ(a.targets[0] + a.targets[1] + a.targets[2], a.elastic_pool_bps);
}

TEST(BandwidthAllocation, ZeroWeightTakesNothingAndDoesNotDilute) {
    const std::vector<BandwidthDemand> demands{elastic(0), elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(1'000, demands);

    EXPECT_EQ(out.targets[0], 0u);
    EXPECT_EQ(out.targets[1], 1'000u);
}

TEST(BandwidthAllocation, AllZeroWeightsLeaveThePoolUnspent) {
    const std::vector<BandwidthDemand> demands{elastic(0), elastic(0)};
    const BandwidthAllocation out = allocate_bandwidth(1'000, demands);

    EXPECT_EQ(out.targets[0], 0u);
    EXPECT_EQ(out.targets[1], 0u);
    EXPECT_EQ(out.elastic_pool_bps, 1'000u);
}

TEST(BandwidthAllocation, ElasticCeilingIsNotRedistributed) {
    // The first stream asks for less than its share; the surplus does
    // not go to the second one.
    const std::vector<BandwidthDemand> demands{elastic(1, 200'000),
                                                elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(1'000'000, demands);

    EXPECT_EQ(out.targets[0], 200'000u);
    EXPECT_EQ(out.targets[1], 500'000u);
    EXPECT_EQ(out.targets[0] + out.targets[1], 700'000u);
    EXPECT_EQ(out.elastic_pool_bps, 1'000'000u);
}

// ---------------------------------------------------------------------------
// The rule in the shape the engine uses it
// ---------------------------------------------------------------------------

TEST(BandwidthAllocation, AudioAndVideoSplitOfOneEstimate) {
    // The engine's own shape: the audio is reserved at 10 % with a floor,
    // the video is elastic and takes the rest.
    const std::vector<BandwidthDemand> demands{reserved(0.1, 16'000),
                                                elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(2'000'000, demands);

    EXPECT_EQ(out.targets[0], 200'000u);
    EXPECT_EQ(out.targets[1], 1'800'000u);
    EXPECT_FALSE(out.deficit);
}

// ---------------------------------------------------------------------------
// S3 — SVC layer groups: same-stream layers are one accounting unit
// ---------------------------------------------------------------------------

/** An elastic demand in SVC layer group `group` (0 = ungrouped). */
BandwidthDemand grouped(std::uint32_t weight, std::uint32_t group) {
    BandwidthDemand d;
    d.reserved = false;
    d.weight = weight;
    d.layer_group = group;
    return d;
}

TEST(BandwidthAllocationSvc, SameGroupLayersAreNotDoubleCounted) {
    // Two SVC layers of ONE stream (weights 1 and 3, group 7) compete
    // against one independent elastic stream (weight 4) for 1 Mbps:
    // the group merges to a single weight-4 demand, so it takes half
    // the pool — exactly what one single stream of weight 4 would take.
    // Counting each layer as an independent encoding would hand the
    // group 1+3 shares against the other's 4 — the same total here by
    // coincidence of weights, so use weights 1+1 vs 2 to expose it:
    // ungrouped 1+1 vs 2 gives each layer 250k and the other 500k too;
    // the decisive case is below with a third stream.
    const std::vector<BandwidthDemand> grouped_demands{
        grouped(1, 7), grouped(3, 7), elastic(4)};
    const BandwidthAllocation out = allocate_bandwidth(1'000'000, grouped_demands);
    EXPECT_EQ(out.targets[0] + out.targets[1], 500'000u);
    EXPECT_EQ(out.targets[2], 500'000u);
    // Intra-group split reuses the members' own weights (1:3).
    EXPECT_EQ(out.targets[0], 125'000u);
    EXPECT_EQ(out.targets[1], 375'000u);
}

TEST(BandwidthAllocationSvc, GroupCompetesOnceNotPerLayer) {
    // The double-count trap: two layers (1+1) plus two independent
    // streams (1 and 1).  Ungrouped, each of the four demands takes
    // 250k.  Grouped, the layers merge into ONE weight-2 demand among
    // three units (2,1,1): the stream takes 500k total — the same sum
    // the two layers would take ungrouped ONLY because weights add up;
    // the real invariant is that a k-layer stream never takes more
    // than its merged weight earns, however many demands it lists.
    // Use a second group to make double-counting visible: two groups
    // of two layers each (1+1, 1+1) vs one stream weight 4: grouped
    // each stream takes 333k-ish (2/8, 2/8, 4/8); ungrouped each layer
    // would take 125k and the stream 500k.
    const std::vector<BandwidthDemand> demands{
        grouped(1, 1), grouped(1, 1), grouped(1, 2), grouped(1, 2),
        elastic(4)};
    const BandwidthAllocation out = allocate_bandwidth(1'000'000, demands);
    EXPECT_EQ(out.targets[0] + out.targets[1], 250'000u);
    EXPECT_EQ(out.targets[2] + out.targets[3], 250'000u);
    EXPECT_EQ(out.targets[4], 500'000u);
    // Intra-group: equal weights split the group share evenly.
    EXPECT_EQ(out.targets[0], 125'000u);
    EXPECT_EQ(out.targets[1], 125'000u);
}

TEST(BandwidthAllocationSvc, UngroupedIsUnchangedRegression) {
    // No layer_group anywhere: results are byte-identical to the
    // pre-S3 rule (simulcast / single-layer regression contract).
    const std::vector<BandwidthDemand> demands{elastic(1), elastic(1),
                                                elastic(2)};
    const BandwidthAllocation out = allocate_bandwidth(1'000'000, demands);
    EXPECT_EQ(out.targets[0], 250'000u);
    EXPECT_EQ(out.targets[1], 250'000u);
    EXPECT_EQ(out.targets[2], 500'000u);
    // Distinct groups per demand degenerate to the ungrouped split.
    const std::vector<BandwidthDemand> distinct{
        grouped(1, 10), grouped(1, 20), grouped(2, 30)};
    const BandwidthAllocation out2 = allocate_bandwidth(1'000'000, distinct);
    EXPECT_EQ(out2.targets, out.targets);
}

TEST(BandwidthAllocationSvc, ReservedAudioUnaffectedByGrouping) {
    const std::vector<BandwidthDemand> demands{
        reserved(0.25, 200'000, 400'000), grouped(1, 5), grouped(1, 5)};
    const BandwidthAllocation out = allocate_bandwidth(1'000'000, demands);
    EXPECT_EQ(out.targets[0], 250'000u);
    EXPECT_EQ(out.targets[1] + out.targets[2], 750'000u);
    EXPECT_EQ(out.elastic_pool_bps, 750'000u);
}

TEST(SvcLadderShares, LayersSumToStreamShare) {
    // Two layers, weights 1:3, no floors: the stream share is divided
    // by the same rule one level down and sums exactly.
    const std::vector<SvcLayerInput> layers{
        SvcLayerInput{1, 640, 360, 0}, SvcLayerInput{3, 1280, 720, 0}};
    const auto shares = allocate_svc_ladder_shares(400'000, layers, 30);
    ASSERT_EQ(shares.size(), 2u);
    EXPECT_EQ(shares[0].allocated_bps, 100'000u);
    EXPECT_EQ(shares[1].allocated_bps, 300'000u);
    EXPECT_EQ(shares[0].allocated_bps + shares[1].allocated_bps, 400'000u);
}

TEST(SvcLadderShares, FloorHoldsWhenBandwidthCollapses) {
    // Tight budget relative to the floors (0.1 bpp at floor height,
    // fps 30):
    //   base 640x360 floor 360 -> 640*360/10*30 = 691'200
    //   top 1280x720 floor 180 ->  320*180/10*30 = 172'800
    // Weight split 1:3 of 1 Mbps gives base 250k (below its floor)
    // and top 750k (577'200 above its own floor).  The base layer —
    // protected first — is topped up from the top layer's surplus
    // only, so the top layer never drops below its own floor and
    // the total stays exactly the stream share: base 691'200,
    // top 308'800.
    const std::vector<SvcLayerInput> layers{
        SvcLayerInput{1, 640, 360, 360}, SvcLayerInput{3, 1280, 720, 180}};
    const auto shares = allocate_svc_ladder_shares(1'000'000, layers, 30);
    ASSERT_EQ(shares.size(), 2u);
    EXPECT_EQ(shares[0].allocated_bps, 691'200u);
    EXPECT_EQ(shares[1].allocated_bps, 308'800u);
    EXPECT_GT(shares[1].allocated_bps, 172'800u);
    EXPECT_EQ(shares[0].allocated_bps + shares[1].allocated_bps, 1'000'000u);

    // True collapse: the share cannot satisfy both floors.  The
    // base layer is protected first and the donor keeps its floor,
    // so the top layer is the one left below its floor target —
    // but the total still sums exactly and nothing is invented.
    const auto tight = allocate_svc_ladder_shares(400'000, layers, 30);
    ASSERT_EQ(tight.size(), 2u);
    EXPECT_EQ(tight[0].allocated_bps + tight[1].allocated_bps, 400'000u);
    EXPECT_GE(tight[1].allocated_bps, 1u);
}

TEST(SvcLadderShares, ZeroShareAndEmptyLayers) {
    const std::vector<SvcLayerInput> layers{SvcLayerInput{1, 640, 360, 0}};
    const auto zero = allocate_svc_ladder_shares(0, layers, 30);
    ASSERT_EQ(zero.size(), 1u);
    EXPECT_EQ(zero[0].allocated_bps, 0u);
    EXPECT_TRUE(allocate_svc_ladder_shares(400'000, {}, 30).empty());
}

TEST(BandwidthAllocation, LargeEstimatesDoNotOverflow) {
    const std::vector<BandwidthDemand> demands{reserved(0.5, 0), elastic(1),
                                                elastic(1)};
    const BandwidthAllocation out = allocate_bandwidth(0xFFFFFFFFu, demands);

    // Half of 0xFFFFFFFF rounds to 2^31 (the .5 rounds up).
    EXPECT_EQ(out.targets[0], 2'147'483'648u);
    EXPECT_EQ(out.targets[1] + out.targets[2], out.elastic_pool_bps);
    EXPECT_FALSE(out.deficit);
}

}  // namespace
