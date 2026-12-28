// Imports for the pinned 7.0.5 runtime. Host work stays on the owner.
addToLibrary({
  IsBrowserAudioSupported: () => LudusBrowserAudio.isSupported(),
  OpenBrowserAudioContext: (session, rate) => LudusBrowserAudio.open(session, rate),
  StartBrowserAudioGuests: (session, render, renderer, workletStack, workletBytes, workerStack, workerBytes,
    maxFrames, workletThreadLocalBytes, commandProbe, refill) =>
    LudusBrowserAudio.start(session, render, renderer, workletStack, workletBytes, workerStack,
      workerBytes, maxFrames, workletThreadLocalBytes, commandProbe, refill),
  ObserveBrowserCommandPublication: (session) => LudusBrowserAudio.beforePublication(session),
  ResumeBrowserAudioContext: (session) => LudusBrowserAudio.resume(session),
  GetBrowserAudioState: (session) => LudusBrowserAudio.getState(session),
  PostBrowserAudioDecode: (session, decode, job) => LudusBrowserAudio.decode(session, decode, job),
  CloseBrowserAudioContext: (session) => LudusBrowserAudio.close(session),
  ReleaseBrowserAudioSession: (session) => LudusBrowserAudio.release(session),
});
