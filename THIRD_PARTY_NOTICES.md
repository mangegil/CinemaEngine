# Third-Party Notices

## DebugMod
Cinema World Editor marker lifecycle and editor-rendering patterns are adapted from DebugMod by Sp0derm0n.
License: MIT. Source: https://github.com/Sp0derm0n/DebugMod

## Object Manipulation Overhaul
Cinema World Editor direct input/picking architecture was informed by Object Manipulation Overhaul by Thiago099 / Ege Yilmaz.
License: MIT. Source: https://github.com/Thiago099/Object-Manipulation-Overhaul

## DebugMod marker adaptation (R48N7)
Reference commit: 0d6b58b0d8f5a5f10cf337862264cc4f4a04896a.
Files: src/DebugMenu/MarkerHandler.cpp (ShowLightMarker, material setup), src/Utils.cpp (clone/attach lifecycle).
Cinema adds an independently transformed live-NiLight pivot, owned node cleanup and ray/bound picking.

MIT License

Copyright (c) 2024 Sp0derm0n

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

## In-Game Patcher reference
https://github.com/RavenKZP/In-Game_Patcher (commit 93f759144e8c9a242e88d21d4347187dd6605856).
Studied Manager.cpp and BOS.cpp for select / snapshot-before-edit / reset semantics.
Its drag implementation delegates to Object Manipulation Overhaul. No Patcher or OMO code is copied in R48N7.

