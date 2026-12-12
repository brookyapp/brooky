// The words of the site, shared by the page, its structured data and
// llms.txt, so that all three say the same. Only what the released app does:
// nothing planned.

export const name = 'Brooky';
export const title = 'Brooky — a free, open-source audio mixer for calls on the Mac';
export const description =
  'Brooky is a free, open-source macOS app that mixes your microphone, the channels of an audio interface, apps and the sound ' +
  'of your Mac into one microphone for Zoom, Teams, OBS and browser calls, with a separate mix for your headphones.';

export const headline = 'Mix your mic, instruments and apps into one call microphone';
export const lead =
  'Brooky combines your microphone, any channels from a multichannel audio interface, apps and the sound of your Mac into ' +
  'Brooky Out, an uncompressed 48 kHz stereo microphone you pick in Zoom, Teams, OBS or a browser. You hear your own mix in headphones.';

export const worksWith = ['Zoom', 'Microsoft Teams', 'Google Meet', 'OBS', 'any app that lets you choose a microphone'];

export const steps = [
  { title: 'Add your inputs', text: 'A microphone, any channel of an audio interface, an app, or everything the Mac plays.' },
  { title: 'Set two mixes', text: 'One goes to the call, the other to your headphones. Each input has its own level in both.' },
  { title: 'Pick Brooky Out', text: 'Choose it as the microphone in your call app. Mixing starts by itself when the call listens.' },
];

export const features = [
  {
    title: 'Channel by channel',
    text: 'Works with audio interfaces of any channel count: take any mono channel or stereo pair, not just inputs 1–2. Every strip has pan or balance, a fader, mute and meters.',
  },
  {
    title: 'Starts with the call',
    text: 'Mixing starts by itself as soon as a call app listens to Brooky Out. No button to remember.',
  },
  {
    title: 'Unplugging is fine',
    text: 'A device unplugged during a call falls silent while the rest plays on, and joins again when it is back.',
  },
  {
    title: 'Different devices together',
    text: 'A USB interface and the built-in microphone, each on its own clock and sample rate, play in one uncompressed 48 kHz stereo mix with clean drift resampling.',
  },
  {
    title: 'Its own audio device',
    text: 'No BlackHole or other drivers, and no changes to macOS security. One administrator password, once.',
  },
  {
    title: 'Remembers your setup',
    text: 'Inputs and levels are kept between launches. Brooky can open at login and updates itself.',
  },
];

export const faq = [
  {
    q: 'What is Brooky?',
    a: 'A mixer for calls on the Mac. It adds a microphone called Brooky Out to macOS and feeds it a mix of your ' +
       'microphone, audio-interface channels, apps and system sound, which you set with faders like on a mixing desk.',
  },
  {
    q: 'Is it free and open source?',
    a: 'Yes. Brooky is free and open source under the GNU GPLv3 license, with no account and no sign-up. You can inspect or build the source code on GitHub.',
  },
  {
    q: 'Which apps can use it?',
    a: 'Any app that lets you choose a microphone: Zoom, Microsoft Teams, OBS, Google Meet and other calls in a ' +
       'browser, recording and streaming apps. Pick Brooky Out as the microphone there.',
  },
  {
    q: 'Can I send a guitar or keyboard from an audio interface in stereo?',
    a: 'Yes. Make a stereo strip from any pair of the interface’s channels, and a mono strip for your voice from another ' +
       'channel or another microphone. The call gets them together, in stereo, while you hear your own balance in headphones.',
  },
  {
    q: 'Can it add the sound of one app, like a video or music player?',
    a: 'Yes, on macOS 14.2 or later: choose the app as an input, or choose the whole Mac. macOS asks once to allow ' +
       'System Audio Recording. The app is still heard on its own output as well.',
  },
  {
    q: 'Do I need BlackHole, Loopback or to turn off System Integrity Protection?',
    a: 'No. Brooky installs its own audio device. That asks for an administrator password once and restarts the ' +
       'Mac’s sound for a moment. Nothing else changes in macOS.',
  },
  {
    q: 'Which Macs does it run on?',
    a: 'macOS 14 Sonoma or later, on Apple silicon and Intel. Brooky Out outputs uncompressed 48 kHz stereo PCM.',
  },
  {
    q: 'Why does macOS stop Brooky the first time I open it?',
    a: 'This early version is not notarized by Apple yet. Open System Settings › Privacy & Security and click Open ' +
       'Anyway, or install with the Terminal command or Homebrew, which skip this step.',
  },
];
