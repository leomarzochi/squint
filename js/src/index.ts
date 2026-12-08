// Public entry (docs/08).
export { createScanner, validateConfig, resolveEngineConfig, type Scanner, type ScannerEvents, type AttachOptions } from './scanner.js';
export { detectCapabilities, chooseVariant } from './caps.js';
export { CameraController, LowLightController, FocusKicker } from './camera.js';
export { FrameSource, type FrameSourceMode } from './frame-source.js';
export { selectFramePaths, processingSize, FRAME_PATH_ORDER } from './frame-path.js';
export { drawQuads, videoToElementTransform } from './overlay.js';
export { classifyTier, TIER_PROFILES } from './tier.js';
export * from './types.js';
