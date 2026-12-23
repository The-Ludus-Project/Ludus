#pragma once

#import <Foundation/Foundation.h>

// The per-launch record that the deployment job reads back (scripts/python/mobile_deploy.py). Shared by the lifecycle
// fixture and the device player, on the main thread.
namespace ludus::mobile
{
/// Start a fresh record in Documents, replacing the previous launch's. Lines also reach the unified log.
void OpenLaunchRecord(NSString* fileName, NSUInteger maximumBytes) noexcept;
/// Append one complete line, including its newline. A record that reaches its limit stops growing.
void WriteLaunchRecord(NSString* line) noexcept;
/// Write the LudusDeploy line naming this process, the stamped build and the launch nonce.
void WriteDeploymentLaunch() noexcept;
void CloseLaunchRecord() noexcept;
} // namespace ludus::mobile
