'use strict';
const {test}=require('node:test');const assert=require('node:assert/strict');
const fs=require('node:fs');const path=require('node:path');
const ROOT=path.resolve(__dirname,'..','..','..');const read=p=>fs.readFileSync(path.join(ROOT,p),'utf8');const exists=p=>fs.existsSync(path.join(ROOT,p));
test('layer groups merge into one accounting unit',()=>{
 const h=read('src/engine/src/bandwidth_allocation.hpp');
 assert.match(h,/layer_group/);assert.match(h,/allocate_svc_ladder_shares/);
 assert.match(h,/encoding ⊃|one accounting unit|never double-counted|double-count/i);
 const t=read('tests/test_bandwidth_allocation.cpp');
 assert.match(t,/SameGroupLayersAreNotDoubleCounted/);
 assert.match(t,/GroupCompetesOnceNotPerLayer/);
 assert.match(t,/UngroupedIsUnchangedRegression/);
});
test('floor holds under collapse with dedicated test',()=>{
 const t=read('tests/test_bandwidth_allocation.cpp');
 assert.match(t,/FloorHoldsWhenBandwidthCollapses/);
 assert.match(t,/SvcLadderShares/);
});
test('stream carries svc layer count fact',()=>{
 assert.match(read('src/engine/src/video_stream_set.hpp'),/svc_send_layers|is_svc_layered/);
 assert.match(read('src/engine/include/nimrtc/engine/svc_config.hpp'),/svc_send_layers\s*=\s*0/);
});
test('changelog records S3',()=>{assert.match(read('CHANGELOG.md'),/S3|layer-aware|layer group/i);});
test('spec present',()=>assert.ok(exists('specs/slices/s3-svc-ladder-split.md')));
