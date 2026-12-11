#pragma once

#include "fixture.hpp"
#include "play_draw.hpp"

#import <QuartzCore/CAMetalLayer.h>

@interface LudusMetalFixture : NSObject
- (instancetype)initWithLayer:(CAMetalLayer*)layer
                   generation:(ludus::graphics::rhi::mobile::uint64)generation
                       report:(ludus::graphics::rhi::mobile::ReportGraphics)report;
- (void)draw:(const ludus::graphics::rhi::mobile::PlayFrame*)frameOrNull;
- (void)suspend;
- (void)retire;
@end
