#pragma once

#include "fixture.hpp"

#import <QuartzCore/CAMetalLayer.h>

@interface LudusMetalFixture : NSObject
- (instancetype)initWithLayer:(CAMetalLayer*)layer
                   generation:(ludus::graphics::rhi::mobile::uint64)generation
                       report:(ludus::graphics::rhi::mobile::ReportGraphics)report;
- (void)draw;
- (void)suspend;
- (void)retire;
@end
