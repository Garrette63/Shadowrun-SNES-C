' Hidden launcher for the Windows desktop/Start Menu shortcut so the console
' subsystem executable does not leave a command window open.
Option Explicit
Dim sh, fso, here
Set sh = CreateObject("WScript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
here = fso.GetParentFolderName(WScript.ScriptFullName)
sh.CurrentDirectory = here
sh.Run """" & here & "\srrun_native.exe"" --frames 0 --native", 0, False
