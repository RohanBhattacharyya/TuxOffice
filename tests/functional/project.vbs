' SPDX-License-Identifier: LGPL-2.1-or-later
Option Explicit
Const pjDoNotSave = 0
Dim app, fs, folder, path, first, successor, dependency

Sub Check(name, passed)
  If Not passed Then
    WScript.Echo "FAIL " & name
    WScript.Quit 1
  End If
  WScript.Echo "PASS " & name
End Sub

Set fs = CreateObject("Scripting.FileSystemObject")
Set folder = fs.CreateFolder(fs.BuildPath(WScript.Arguments(0), fs.GetTempName))
path = fs.BuildPath(folder.Path, "Schedule.mpp")
Set app = CreateObject("MSProject.Application")
app.Visible = True
Check "create project", app.FileNew()

Set first = app.ActiveProject.Tasks.Add("Scope project")
Set successor = app.ActiveProject.Tasks.Add("Deliver project")
first.Manual = False
successor.Manual = False
first.Duration = 480
successor.Duration = 960
successor.LinkPredecessors first
app.CalculateProject
Check "calculate finish-to-start dependency", successor.Start >= first.Finish
Check "save MPP", app.FileSaveAs(path)
Check "close MPP", app.FileClose()
Check "reopen MPP", app.FileOpenEx(path)

Set successor = app.ActiveProject.Tasks(2)
Set dependency = successor.TaskDependencies(1)
Check "saved task name and duration", successor.Name = "Deliver project" And successor.Duration = 960
Check "saved predecessor and schedule", dependency.From.Name = "Scope project" And successor.Start >= dependency.From.Finish
Check "close reopened MPP", app.FileClose(pjDoNotSave)
app.Quit
WScript.Echo "RESULT project complete"
