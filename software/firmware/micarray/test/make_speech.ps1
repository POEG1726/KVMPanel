# Generate the simulation speech with the Windows speech synthesizer.
# Output: 48 kHz 16-bit mono WAV, default build/micarray/speech.wav.
param([string]$Out = "$PSScriptRoot\..\..\..\..\build\micarray\speech.wav")

Add-Type -AssemblyName System.Speech
$synth = New-Object System.Speech.Synthesis.SpeechSynthesizer
$voice = $synth.GetInstalledVoices() | Where-Object { $_.Enabled -and $_.VoiceInfo.Culture.Name -eq 'zh-CN' } |
    Select-Object -First 1
if ($voice) { $synth.SelectVoice($voice.VoiceInfo.Name) }
$format = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(48000,
    [System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen, [System.Speech.AudioFormat.AudioChannel]::Mono)
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
$synth.SetOutputToWaveFile($Out, $format)
$prompt = New-Object System.Speech.Synthesis.PromptBuilder
# Only en-US voices ship with Windows; a zh-CN voice reads the Chinese lines when installed.
$lines = if ($voice) { @(
    '打开机箱侧板，检查显卡风扇的转速。',
    '请把录音设备切换到 KVMPanel 麦克风。',
    '今天的测试包括语音识别和聊天两种用途。',
    '降噪强度从关闭一直调到最强，比较识别结果。',
    '说话人站在板子左前方大约八十厘米的位置。',
    '如果方向跟踪正常，换到右侧以后两秒内应该跟上。'
) } else { @(
    'Open the side panel and check the graphics card fan speed.',
    'Switch the recording device to the KVM panel microphone.',
    'Today we test speech recognition and voice chat.',
    'Turn the noise reduction from off to the strongest setting and compare.',
    'The speaker stands about eighty centimeters to the front left of the board.',
    'When the speaker moves to the right, the beam should follow within two seconds.'
) }
foreach ($line in $lines) {
    $prompt.AppendText($line)
    $prompt.AppendBreak([TimeSpan]::FromMilliseconds(700))
}
$synth.Speak($prompt)
$synth.Dispose()
Write-Output "voice: $(if ($voice) { $voice.VoiceInfo.Name } else { 'default' })"
Write-Output (Resolve-Path $Out)
