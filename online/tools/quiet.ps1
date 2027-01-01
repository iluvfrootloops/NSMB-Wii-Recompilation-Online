# Test games beside someone using the PC: no sound, no window on any screen or in the taskbar, no focus taken, and only
# half of the processor, after everything else. For the test scripts (". quiet.ps1"); never for the player's own sessions.
$env:SDL_AUDIO_DRIVER = 'dummy'          # (the player's volume setting is left alone)
$env:AURORA_TEST_NOACTIVATE = '2'
$me = Get-Process -Id $PID               # (what is started from here takes both on)
$me.PriorityClass = 'Idle'
$me.ProcessorAffinity = 0xFF00
