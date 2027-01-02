' tla_helper.vbs: runs on the TLA714 (Windows 2000), started by hand.
'
' It asks the dev PC for a command over HTTP, runs it through Tektronix's TPI
' (COM, on this machine only) and sends the result back.  See README.md.
'
' - It only makes outgoing connections, to the one address below.  It opens no
'   port on the TLA and changes no Windows or DCOM setting.
' - It knows the commands in RunCommand and nothing else.
' - Start it from the account that runs the TLA application, with that
'   application already open.
' - If the dev PC is off or frozen it keeps the capture and keeps asking.
'
' Usage: double-click it, or: cscript //nologo tla_helper.vbs [http://address:port]
' Stop it with Ctrl+C, or close its window.

Option Explicit

Const HELPER_VERSION = "2"
Const CHUNK_CHARS = 65536

Dim server, fso, shell, tla, lastSeen
server = "@@SERVER@@"      ' tla.ps1 fills this in when the TLA downloads the file
Set fso = CreateObject("Scripting.FileSystemObject")
Set shell = CreateObject("WScript.Shell")
Set tla = Nothing

' Double-clicked: start again in a console window.
If InStr(LCase(WScript.FullName), "cscript") = 0 Then
    shell.Run "cmd /k cscript //nologo """ & WScript.ScriptFullName & """", 1, False
    WScript.Quit
End If

If WScript.Arguments.Count > 0 Then server = WScript.Arguments(0)
If Left(server, 7) <> "http://" Then
    WScript.Echo "No dev PC address. Download this file from tla.ps1, or give http://address:port."
    WScript.Quit 2
End If

WScript.Echo "TLA helper " & HELPER_VERSION & ", dev PC " & server
WScript.Echo "Waiting for tla.ps1 on the dev PC. Ctrl+C stops this."
lastSeen = False
Do
    Poll
Loop

' ---- talking to the dev PC ----

Function Post(path, body, reply)
    Dim http
    Post = False
    reply = ""
    On Error Resume Next
    Set http = CreateObject("Microsoft.XMLHTTP")
    http.open "POST", server & path, False
    http.setRequestHeader "Content-Type", "text/plain"
    http.send body
    If Err.Number = 0 Then
        If http.status = 200 Then
            reply = http.responseText
            Post = (Err.Number = 0)
        End If
    End If
    Err.Clear
End Function

Sub Poll
    Dim reply, parts, ok, text, i, ignored
    If Not Post("/next", HELPER_VERSION, reply) Then
        If lastSeen Then WScript.Echo Now & "  dev PC gone, still waiting"
        lastSeen = False
        WScript.Sleep 1500
        Exit Sub
    End If
    If Not lastSeen Then WScript.Echo Now & "  dev PC connected"
    lastSeen = True
    parts = Split(reply, "|")
    If UBound(parts) < 1 Then
        WScript.Sleep 300
        Exit Sub
    End If
    WScript.Echo Now & "  " & parts(1)
    ok = RunCommand(parts, text)
    If Not ok Then WScript.Echo "    FAILED: " & text
    For i = 1 To 5
        If Post("/result?id=" & parts(0) & "&ok=" & Abs(CInt(ok)), text, ignored) Then Exit Sub
        WScript.Sleep 1000
    Next
    WScript.Echo "    could not send the result"
End Sub

' ---- commands ----

Function Failed(what)
    Failed = what & ": error 0x" & Hex(Err.Number) & " " & Err.Description
    Err.Clear
End Function

' parts: id | command | arguments.  True: text is the result.  False: text is why not.
Function RunCommand(parts, text)
    Dim sys, status
    RunCommand = False
    On Error Resume Next

    If Not GetSystem(sys, text) Then Exit Function

    Select Case parts(1)
    Case "info"
        text = Info(sys)
        RunCommand = True
    Case "start"
        sys.Run
        If Err.Number <> 0 Then
            text = Failed("Run")
        Else
            text = "started"
            RunCommand = True
        End If
    Case "stop"
        sys.Stop
        If Err.Number <> 0 Then
            text = Failed("Stop")
        Else
            text = "stop sent"
            RunCommand = True
        End If
    Case "status"
        status = sys.GetRunStatus
        If Err.Number <> 0 Then
            text = Failed("GetRunStatus")
        Else
            text = CStr(status)
            RunCommand = True
        End If
    Case "pull"
        RunCommand = Pull(sys, parts, text)
    Case "load"
        RunCommand = LoadSaved(sys, parts, text)
    Case Else
        text = "unknown command " & parts(1)
    End Select
End Function

' One connection, kept.  Tried again if the TLA application was closed since.
Function GetSystem(sys, text)
    Dim i, version
    GetSystem = False
    On Error Resume Next
    For i = 1 To 2
        Err.Clear
        If tla Is Nothing Then Set tla = CreateObject("TLA700.Application")
        If Err.Number = 0 Then Set sys = tla.GetSystem
        If Err.Number = 0 Then version = sys.GetSWVersion
        If Err.Number = 0 Then
            GetSystem = True
            Exit Function
        End If
        text = Failed("Connect to the TLA application")
        Set tla = Nothing
    Next
End Function

Function Flat(v)
    If IsArray(v) Then
        Flat = Join(v, ", ")
    Else
        Flat = CStr(v)
    End If
End Function

' Text lines "name=value".  A call that fails gives its error as the value, so
' one missing call does not hide the rest.
Function Info(sys)
    Dim out, first, count, slot, la, v
    On Error Resume Next
    v = Empty: v = sys.GetSWVersion
    out = Line("tla_version", v)
    v = Empty: v = Flat(sys.GetModuleNames)
    out = out & Line("modules", v)
    v = Empty: v = sys.GetRunStatus
    out = out & Line("run_status", v)
    first = sys.GetFirstModuleSlot
    out = out & Line("first_slot", first)
    count = sys.GetNumModuleSlots
    out = out & Line("slots", count)
    If IsEmpty(first) Or IsEmpty(count) Then
        Info = out
        Exit Function
    End If
    For slot = first To first + count - 1
        If FindLA(sys, slot, la) Then
            v = Empty: v = sys.GetModuleTypeBySlot(CLng(slot))
            out = out & Line("slot" & slot & "_type", v)
            v = Empty: v = la.Name
            out = out & Line("slot" & slot & "_name", v)
            v = Empty: v = la.MemoryDepth
            out = out & Line("slot" & slot & "_depth", v)
            v = Empty: v = Flat(la.GetGroupNames)
            out = out & Line("slot" & slot & "_groups", v)
            v = Empty: v = la.GetNumSamples(0)
            out = out & Line("slot" & slot & "_samples", v)
        End If
    Next
    Info = out
End Function

Function Line(name, value)
    If Err.Number <> 0 Then
        Line = name & "=(" & Failed("not available") & ")" & vbCrLf
    Else
        Line = name & "=" & value & vbCrLf
    End If
End Function

' True if this slot holds a logic analyzer module: only those have channel groups.
Function FindLA(sys, slot, la)
    Dim groups
    On Error Resume Next
    Set la = Nothing
    Set la = sys.GetModuleBySlot(CLng(slot))
    groups = la.GetGroupNames
    FindLA = (Err.Number = 0)
    Err.Clear
End Function

' load | name: the saved system triggers\<name>.tla next to this file.  It has the
' names, the groups and the trigger.  Only from that folder, and only reading.
Function LoadSaved(sys, parts, text)
    Dim path, i, c, status
    LoadSaved = False
    If UBound(parts) < 2 Then text = "no name": Exit Function
    If Len(parts(2)) = 0 Or Len(parts(2)) > 40 Then text = "bad name": Exit Function
    For i = 1 To Len(parts(2))
        c = Mid(parts(2), i, 1)
        If InStr("abcdefghijklmnopqrstuvwxyz0123456789-", c) = 0 Then text = "bad name": Exit Function
    Next
    path = fso.BuildPath(fso.GetParentFolderName(WScript.ScriptFullName), "triggers\" & parts(2) & ".tla")
    If Not fso.FileExists(path) Then text = "no file " & path: Exit Function
    On Error Resume Next
    status = sys.GetRunStatus
    If Err.Number <> 0 Then text = Failed("GetRunStatus"): Exit Function
    If status = 0 Then text = "a capture is running": Exit Function
    sys.LoadSystem CStr(path)
    If Err.Number <> 0 Then text = Failed("LoadSystem"): Exit Function
    text = "loaded " & path
    LoadSaved = True
End Function

' pull | slot (0 = first logic analyzer) | first sample | number of samples (0 = all)
Function Pull(sys, parts, text)
    Dim la, slot, first, want, total, path, file, seq, block, ignored, s0, n
    Pull = False
    On Error Resume Next
    slot = CLng(parts(2)): first = CLng(parts(3)): want = CLng(parts(4))
    If Err.Number <> 0 Then text = Failed("arguments"): Exit Function

    If slot = 0 Then
        s0 = sys.GetFirstModuleSlot
        n = sys.GetNumModuleSlots
        If Err.Number <> 0 Then text = Failed("GetNumModuleSlots"): Exit Function
        For slot = s0 To s0 + n - 1
            If FindLA(sys, slot, la) Then Exit For
        Next
        If slot > s0 + n - 1 Then text = "no logic analyzer module found": Exit Function
    ElseIf Not FindLA(sys, slot, la) Then
        text = "no logic analyzer module in slot " & slot
        Exit Function
    End If

    total = la.GetNumSamples(0)
    If Err.Number <> 0 Then text = Failed("GetNumSamples"): Exit Function
    If total <= first Then text = "only " & total & " samples captured": Exit Function
    If want = 0 Or want > total - first Then want = total - first

    ' main data set, every group and the timestamp, commas
    ignored = la.DefineDataFormat(0, "AllGroupsWithTimestamp", 3)
    If Err.Number <> 0 Then text = Failed("DefineDataFormat"): Exit Function
    path = fso.BuildPath(fso.GetSpecialFolder(2), "isa8888_tla.txt")
    la.ExportData CLng(first), CLng(want), CStr(path), 1
    If Err.Number <> 0 Then text = Failed("ExportData"): Exit Function

    Set file = fso.OpenTextFile(path, 1)
    If Err.Number <> 0 Then text = Failed("open the export"): Exit Function
    seq = 0
    Do Until file.AtEndOfStream
        block = file.Read(CHUNK_CHARS)
        If Err.Number <> 0 Then text = Failed("read the export"): file.Close: Exit Function
        If Not SendBlock(parts(0), seq, block) Then
            text = "sending the data failed at block " & seq
            file.Close
            Exit Function
        End If
        seq = seq + 1
    Loop
    file.Close
    text = "slot=" & slot & vbCrLf & "first=" & first & vbCrLf & "samples=" & want & vbCrLf & _
           "captured=" & total & vbCrLf & "blocks=" & seq & vbCrLf & "bytes=" & fso.GetFile(path).Size
    Pull = True
End Function

Function SendBlock(id, seq, block)
    Dim i, ignored
    SendBlock = True
    For i = 1 To 5
        If Post("/data?id=" & id & "&seq=" & seq, block, ignored) Then Exit Function
        WScript.Sleep 1000
    Next
    SendBlock = False
End Function
