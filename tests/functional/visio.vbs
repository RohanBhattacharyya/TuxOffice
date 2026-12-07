' SPDX-License-Identifier: LGPL-2.1-or-later
Option Explicit
Dim app, fs, folder, path, png, doc, page, first, last, connector, endpoint, vertex, connectorID

Sub Check(name, passed)
  If Not passed Then
    WScript.Echo "FAIL " & name
    WScript.Quit 1
  End If
  WScript.Echo "PASS " & name
End Sub

Set fs = CreateObject("Scripting.FileSystemObject")
Set folder = fs.CreateFolder(fs.BuildPath(WScript.Arguments(0), fs.GetTempName))
path = fs.BuildPath(folder.Path, "Drawing.vsdx")
png = fs.BuildPath(folder.Path, "Drawing.png")
Set app = CreateObject("Visio.Application")
app.Visible = True
Set doc = app.Documents.Add("")
Set page = doc.Pages(1)
Set first = page.DrawRectangle(1, 2, 3, 3)
first.Text = "Start process"
Set last = page.DrawRectangle(5, 2, 7, 3)
last.Text = "End process"
Set connector = page.DrawLine(3, 2.5, 5, 2.5)
' A plain line supports static glue to geometry vertices.
Set endpoint = connector.CellsU("BeginX")
Set vertex = first.CellsU("Geometry1.X3")
endpoint.GlueTo vertex
Set endpoint = connector.CellsU("EndX")
Set vertex = last.CellsU("Geometry1.X1")
endpoint.GlueTo vertex
connector.CellsU("EndArrow").FormulaU = "13"
connectorID = connector.ID
Check "glue both connector endpoints", connector.Connects.Count = 2

doc.SaveAs path
doc.Close
Set doc = app.Documents.Open(path)
Set page = doc.Pages(1)
Check "reopen VSDX with three shapes", page.Shapes.Count = 3
Check "saved labels", page.Shapes(1).Text = "Start process" And page.Shapes(2).Text = "End process"
Set connector = page.Shapes.ItemFromID(connectorID)
Check "saved connector attachments", connector.Connects.Count = 2
page.Export png
Check "export rendered page to PNG", fs.GetFile(png).Size > 0
doc.Close
app.Quit
WScript.Echo "RESULT visio complete"
