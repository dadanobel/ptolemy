/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Independent macOS decoder for the original, generated 16x16 PCM-in-AVC clip. */
#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>
#include <stdio.h>
int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc != 2)
            return 2;
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:@(argv[1])] options:nil];
        NSError *error = nil;
        int tracks = 0;
        for (AVAssetTrack *track in asset.tracks) {
            BOOL video = [track.mediaType isEqualToString:AVMediaTypeVideo];
            NSDictionary *settings = video ? @{
                (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
            }
                                           : @{
                                                 AVFormatIDKey : @(kAudioFormatLinearPCM),
                                                 AVLinearPCMBitDepthKey : @16,
                                                 AVLinearPCMIsFloatKey : @NO
                                             };
            AVAssetReader *reader = [[AVAssetReader alloc] initWithAsset:asset error:&error];
            AVAssetReaderTrackOutput *out = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track
                                                                                       outputSettings:settings];
            [reader addOutput:out];
            if (![reader startReading]) {
                NSLog(@"%@", reader.error);
                return 1;
            }
            NSUInteger count = 0;
            CMSampleBufferRef sample;
            while ((sample = [out copyNextSampleBuffer])) {
                if (video) {
                    CVPixelBufferRef frame = CMSampleBufferGetImageBuffer(sample);
                    if (!frame || CVPixelBufferLockBaseAddress(frame, kCVPixelBufferLock_ReadOnly))
                        return 1;
                    uint8_t *y = CVPixelBufferGetBaseAddressOfPlane(frame, 0);
                    if (!y || CVPixelBufferGetWidth(frame) != 16 || CVPixelBufferGetHeight(frame) != 16 ||
                        y[0] != 32 + count * 12)
                        return 1;
                    CVPixelBufferUnlockBaseAddress(frame, kCVPixelBufferLock_ReadOnly);
                } else {
                    CMBlockBufferRef pcm = CMSampleBufferGetDataBuffer(sample);
                    char *samples;
                    size_t contiguous, total;
                    if (!pcm || CMBlockBufferGetDataPointer(pcm, 0, &contiguous, &total, &samples) ||
                        contiguous != total)
                        return 1;
                    for (size_t i = 0; i < total; i++)
                        if (samples[i])
                            return 1;
                }
                count += CMSampleBufferGetNumSamples(sample);
                CFRelease(sample);
            }
            if (reader.status != AVAssetReaderStatusCompleted) {
                NSLog(@"%@", reader.error);
                return 1;
            }
            printf("%s: %lu decoded samples\n", video ? "video" : "audio", (unsigned long)count);
            /* Some Apple readers trim the conventional AAC encoder delay (2112 PCM frames). */
            if (video ? count != 4 : (count != 16384 && count != 14272))
                return 1;
            tracks++;
        }
        return tracks == 2 ? 0 : 1;
    }
}
