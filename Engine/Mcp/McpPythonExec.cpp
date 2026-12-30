/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// Python.h must be included before any standard header.
#undef Py_LIMITED_API
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Mcp/McpPythonExec.h"

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonParseError>

#include "Engine/AppManager.h"

NATRON_NAMESPACE_ENTER

namespace {

#include "McpGateSource.inc"

static const char kMcpExecHelper[] = R"MCPEXEC(

def __natron_mcp_exec(code, use_gate):
    import json as _json
    import io as _io
    import traceback as _traceback
    import contextlib as _contextlib

    def _jsonable(v):
        try:
            _json.dumps(v)
            return v
        except Exception:
            return str(v)

    if use_gate:
        try:
            violations = check_source(code)
        except Exception as exc:
            return _json.dumps({"status": "error", "result": "safety gate failure: %s" % exc,
                                "stdout": "", "stderr": ""})
        if violations:
            return _json.dumps({"status": "blocked", "result": None, "stdout": "", "stderr": "",
                                "violations": violations[:5]})

    ns = {}
    try:
        import NatronEngine
        ns["NatronEngine"] = NatronEngine
        for k, v in vars(NatronEngine).items():
            if not k.startswith("_"):
                ns[k] = v
        core = getattr(NatronEngine, "natron", None)
        ns["natron"] = core
        app = None
        if core is not None:
            for meth in ("getInstance", "getAppInstance"):
                fn = getattr(core, meth, None)
                if fn:
                    try:
                        app = fn(0)
                        if app is not None:
                            break
                    except Exception:
                        pass
        if app is not None:
            ns["app"] = app
    except Exception:
        pass
    try:
        import NatronGui
        ns["NatronGui"] = NatronGui
        for k, v in vars(NatronGui).items():
            if not k.startswith("_"):
                ns[k] = v
    except Exception:
        pass

    out = _io.StringIO()
    err = _io.StringIO()
    status = "ok"
    try:
        with _contextlib.redirect_stdout(out), _contextlib.redirect_stderr(err):
            try:
                value = eval(compile(code, "<natron-mcp-exec>", "eval"), ns)
            except SyntaxError:
                exec(compile(code, "<natron-mcp-exec>", "exec"), ns)
                value = ns.get("result")
        value = _jsonable(value)
    except Exception:
        status = "error"
        value = _traceback.format_exc(limit=8)
    return _json.dumps({"status": status, "result": value,
                        "stdout": out.getvalue()[-4000:], "stderr": err.getvalue()[-4000:]})

)MCPEXEC";

QJsonObject
errorResult(const QString& message)
{
    QJsonObject o;
    o.insert(QString::fromUtf8("status"), QString::fromUtf8("error"));
    o.insert(QString::fromUtf8("result"), message);
    o.insert(QString::fromUtf8("stdout"), QString());
    o.insert(QString::fromUtf8("stderr"), QString());
    return o;
}

} // anonymous namespace

QJsonObject
mcpExecPython(const QString& code, bool useGate)
{
    PythonGILLocker guard;

    QByteArray script = QByteArray(kMcpGateSource);
    script += QByteArray(kMcpExecHelper);

    PyObject* dict = PyDict_New();
    if (!dict) {
        return errorResult(QString::fromUtf8("failed to allocate Python namespace"));
    }
    PyObject* builtins = PyEval_GetBuiltins();
    if (builtins) {
        PyDict_SetItemString(dict, "__builtins__", builtins);
    }

    PyObject* run = PyRun_String(script.constData(), Py_file_input, dict, dict);
    if (!run) {
        PyObject *excType = 0, *excValue = 0, *excTrace = 0;
        PyErr_Fetch(&excType, &excValue, &excTrace);
        PyErr_NormalizeException(&excType, &excValue, &excTrace);
        QString msg = QString::fromUtf8("failed to initialise Python exec helper");
        if (excValue) {
            PyObject* s = PyObject_Str(excValue);
            if (s) {
                msg = QString::fromUtf8( PyUnicode_AsUTF8(s) ? PyUnicode_AsUTF8(s) : "" );
                Py_DECREF(s);
            }
        }
        Py_XDECREF(excType);
        Py_XDECREF(excValue);
        Py_XDECREF(excTrace);
        Py_DECREF(dict);
        return errorResult(msg);
    }
    Py_DECREF(run);

    PyObject* fn = PyDict_GetItemString(dict, "__natron_mcp_exec");
    if (!fn || !PyCallable_Check(fn)) {
        Py_DECREF(dict);
        return errorResult(QString::fromUtf8("Python exec helper missing"));
    }

    QByteArray utf8 = code.toUtf8();
    PyObject* pyCode = PyUnicode_FromStringAndSize(utf8.constData(), utf8.size());
    PyObject* pyGate = PyBool_FromLong(useGate ? 1 : 0);
    PyObject* result = 0;
    if (pyCode && pyGate) {
        result = PyObject_CallFunctionObjArgs(fn, pyCode, pyGate, NULL);
    }
    Py_XDECREF(pyCode);
    Py_XDECREF(pyGate);

    if (!result) {
        PyObject *excType = 0, *excValue = 0, *excTrace = 0;
        PyErr_Fetch(&excType, &excValue, &excTrace);
        PyErr_NormalizeException(&excType, &excValue, &excTrace);
        QString msg = QString::fromUtf8("Python exec helper failed");
        if (excValue) {
            PyObject* s = PyObject_Str(excValue);
            if (s) {
                msg = QString::fromUtf8( PyUnicode_AsUTF8(s) ? PyUnicode_AsUTF8(s) : "" );
                Py_DECREF(s);
            }
        }
        Py_XDECREF(excType);
        Py_XDECREF(excValue);
        Py_XDECREF(excTrace);
        Py_DECREF(dict);
        return errorResult(msg);
    }

    const char* jsonStr = PyUnicode_Check(result) ? PyUnicode_AsUTF8(result) : 0;
    QJsonObject out;
    if (jsonStr) {
        QJsonParseError perr;
        QJsonDocument doc = QJsonDocument::fromJson(QByteArray(jsonStr), &perr);
        if (perr.error == QJsonParseError::NoError && doc.isObject()) {
            out = doc.object();
        } else {
            out = errorResult(QString::fromUtf8("exec helper returned invalid JSON"));
        }
    } else {
        out = errorResult(QString::fromUtf8("exec helper returned a non-string result"));
    }
    Py_DECREF(result);
    Py_DECREF(dict);
    return out;
}

NATRON_NAMESPACE_EXIT
