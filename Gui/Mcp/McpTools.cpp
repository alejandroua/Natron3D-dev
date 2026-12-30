/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#include "McpTools.h"

#include <QtGlobal>
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QPushButton>
#include <QStringList>
#include <QUuid>
#include <QWidget>

#include <memory>
#include <vector>

#include "Global/Macros.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Mcp/McpPythonExec.h"
#include "Engine/Mcp/McpPreferences.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Project.h"
#include "Engine/PyAppInstance.h"
#include "Engine/PyNode.h"
#include "Engine/PyParameter.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

namespace McpTools {

namespace {

typedef std::unique_ptr<NATRON_PYTHON_NAMESPACE::Param> ParamPtr;

NATRON_PYTHON_NAMESPACE::Param*
wrapKnob(const KnobIPtr& knob)
{
    if (!knob) {
        return 0;
    }
    return NATRON_PYTHON_NAMESPACE::Effect::createParamWrapperForKnob(knob);
}

AppInstancePtr
currentApp()
{
    AppInstancePtr app = appPTR->getTopLevelInstance();
    if (!app) {
        app = appPTR->getAppInstance(0);
    }
    if (!app || !app->getProject()) {
        throw McpToolError(QString::fromUtf8("no active Natron project"));
    }
    return app;
}

NodesList
allNodes(const AppInstancePtr& app)
{
    if (!app || !app->getProject()) {
        return NodesList();
    }
    return app->getProject()->getNodes();
}

NodePtr
findNode(const AppInstancePtr& app, const QString& name)
{
    if (!app || !app->getProject()) {
        throw McpToolError(QString::fromUtf8("node not found: ") + name);
    }
    NodePtr node = app->getProject()->getNodeByFullySpecifiedName(name.toStdString());
    if ( !node || !node->isActivated() ) {
        node.reset();
        const NodesList nodes = allNodes(app);
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            if ( (*it)->isActivated() && QString::fromStdString( (*it)->getScriptName_mt_safe() ) == name ) {
                node = *it;
                break;
            }
        }
    }
    if (!node) {
        throw McpToolError(QString::fromUtf8("node not found: ") + name);
    }
    return node;
}

void
requireArg(const QJsonObject& args, const char* name, QJsonValue* out = 0)
{
    const QString key = QString::fromUtf8(name);
    if ( !args.contains(key) || args.value(key).isUndefined() ) {
        throw McpToolError(QString::fromUtf8("missing required arg(s): ") + key);
    }
    if (out) {
        *out = args.value(key);
    }
}

QString
requireString(const QJsonObject& args, const char* name)
{
    QJsonValue v;
    requireArg(args, name, &v);
    if ( !v.isString() ) {
        throw McpToolError(QString::fromUtf8("invalid argument type for ") + QString::fromUtf8(name) + QString::fromUtf8(": expected string"));
    }
    return v.toString();
}

double
toDouble(const QJsonValue& v, const QString& what)
{
    if ( v.isDouble() ) {
        return v.toDouble();
    }
    if ( v.isString() ) {
        bool ok = false;
        const double d = v.toString().toDouble(&ok);
        if (ok) {
            return d;
        }
    }
    if ( v.isBool() ) {
        return v.toBool() ? 1.0 : 0.0;
    }
    throw McpToolError(QString::fromUtf8("invalid numeric value for ") + what);
}

int
toInt(const QJsonValue& v, const QString& what)
{
    if ( v.isDouble() ) {
        return (int)v.toDouble();
    }
    if ( v.isString() ) {
        bool ok = false;
        const int i = v.toString().toInt(&ok);
        if (ok) {
            return i;
        }
    }
    if ( v.isBool() ) {
        return v.toBool() ? 1 : 0;
    }
    throw McpToolError(QString::fromUtf8("invalid integer value for ") + what);
}

bool
optionalBool(const QJsonObject& args, const char* name, bool def)
{
    const QJsonValue v = args.value(QString::fromUtf8(name));
    if ( v.isUndefined() || v.isNull() ) {
        return def;
    }
    return v.toBool(def);
}

int
optionalInt(const QJsonObject& args, const char* name, int def)
{
    const QJsonValue v = args.value(QString::fromUtf8(name));
    if ( v.isUndefined() || v.isNull() ) {
        return def;
    }
    return toInt(v, QString::fromUtf8(name));
}

QJsonValue
nullValue()
{
    return QJsonValue(QJsonValue::Null);
}

QString
typeNameOf(const NATRON_PYTHON_NAMESPACE::Param* p)
{
    return p ? p->getTypeName() : QString();
}

bool
isNoValueType(const QString& typeName)
{
    return typeName.contains(QString::fromUtf8("Page"))
           || typeName.contains(QString::fromUtf8("Button"))
           || typeName.contains(QString::fromUtf8("Action"))
           || typeName.contains(QString::fromUtf8("Separator"))
           || typeName.contains(QString::fromUtf8("Group"));
}

QJsonValue
paramValue(NATRON_PYTHON_NAMESPACE::Param* p)
{
    using namespace NATRON_PYTHON_NAMESPACE;
    if (!p) {
        return nullValue();
    }
    const QString type = typeNameOf(p);
    if ( isNoValueType(type) ) {
        return nullValue();
    }
    if ( StringParamBase* s = dynamic_cast<StringParamBase*>(p) ) {
        return QJsonValue( s->get() );
    }
    if ( BooleanParam* b = dynamic_cast<BooleanParam*>(p) ) {
        return QJsonValue( b->getValue() );
    }
    if ( ChoiceParam* c = dynamic_cast<ChoiceParam*>(p) ) {
        return QJsonValue( c->getValue() );
    }
    int dims = p->getNumDimensions();
    if (dims < 1) {
        dims = 1;
    }
    const int n = qMin(dims, 16);
    QJsonArray arr;
    if ( IntParam* ip = dynamic_cast<IntParam*>(p) ) {
        for (int d = 0; d < n; ++d) {
            arr.append( ip->getValue(d) );
        }
    } else if ( DoubleParam* dp = dynamic_cast<DoubleParam*>(p) ) {
        for (int d = 0; d < n; ++d) {
            arr.append( dp->getValue(d) );
        }
    } else if ( ColorParam* cp = dynamic_cast<ColorParam*>(p) ) {
        for (int d = 0; d < n; ++d) {
            arr.append( cp->getValue(d) );
        }
    } else {
        return nullValue();
    }
    if (arr.size() == 1) {
        return arr.at(0);
    }
    return QJsonValue(arr);
}

void
setParamValueAtDimension(NATRON_PYTHON_NAMESPACE::Param* p, const QJsonValue& value, int dim)
{
    using namespace NATRON_PYTHON_NAMESPACE;
    if ( StringParamBase* s = dynamic_cast<StringParamBase*>(p) ) {
        if ( !value.isString() ) {
            throw McpToolError(QString::fromUtf8("expected a string value"));
        }
        s->setValue( value.toString() );
        return;
    }
    if ( BooleanParam* b = dynamic_cast<BooleanParam*>(p) ) {
        if ( value.isBool() ) {
            b->setValue( value.toBool() );
        } else if ( value.isDouble() ) {
            b->setValue( value.toDouble() != 0. );
        } else {
            throw McpToolError(QString::fromUtf8("expected a boolean value"));
        }
        return;
    }
    if ( ChoiceParam* c = dynamic_cast<ChoiceParam*>(p) ) {
        if ( value.isString() ) {
            c->setValue( value.toString() );
        } else {
            c->setValue( toInt(value, QString::fromUtf8("choice")) );
        }
        return;
    }
    if ( IntParam* ip = dynamic_cast<IntParam*>(p) ) {
        ip->setValue( toInt(value, QString::fromUtf8("int")), dim );
        return;
    }
    if ( DoubleParam* dp = dynamic_cast<DoubleParam*>(p) ) {
        dp->setValue( toDouble(value, QString::fromUtf8("double")), dim );
        return;
    }
    if ( ColorParam* cp = dynamic_cast<ColorParam*>(p) ) {
        cp->setValue( toDouble(value, QString::fromUtf8("color")), dim );
        return;
    }
    throw McpToolError(QString::fromUtf8("knob of type ") + typeNameOf(p) + QString::fromUtf8(" has no settable value"));
}

void
setParamValue(NATRON_PYTHON_NAMESPACE::Param* p, const QJsonValue& value)
{
    if (!p) {
        throw McpToolError(QString::fromUtf8("no such knob"));
    }
    const QString type = typeNameOf(p);
    if ( isNoValueType(type) ) {
        throw McpToolError(QString::fromUtf8("knob of type ") + type + QString::fromUtf8(" has no settable value"));
    }
    if ( value.isArray() ) {
        int dims = p->getNumDimensions();
        if (dims < 1) {
            dims = 1;
        }
        const QJsonArray arr = value.toArray();
        const int n = qMin( dims, arr.size() );
        for (int d = 0; d < n; ++d) {
            setParamValueAtDimension(p, arr.at(d), d);
        }
    } else {
        setParamValueAtDimension(p, value, 0);
    }
}

QJsonValue
paramValueAtTime(NATRON_PYTHON_NAMESPACE::Param* p, double time, int dim)
{
    using namespace NATRON_PYTHON_NAMESPACE;
    if (!p) {
        return nullValue();
    }
    if ( StringParamBase* s = dynamic_cast<StringParamBase*>(p) ) {
        return QJsonValue( s->getValueAtTime(time) );
    }
    if ( BooleanParam* b = dynamic_cast<BooleanParam*>(p) ) {
        return QJsonValue( b->getValueAtTime(time) );
    }
    if ( ChoiceParam* c = dynamic_cast<ChoiceParam*>(p) ) {
        return QJsonValue( c->getValueAtTime(time) );
    }
    if ( IntParam* ip = dynamic_cast<IntParam*>(p) ) {
        return QJsonValue( ip->getValueAtTime(time, dim) );
    }
    if ( DoubleParam* dp = dynamic_cast<DoubleParam*>(p) ) {
        return QJsonValue( dp->getValueAtTime(time, dim) );
    }
    if ( ColorParam* cp = dynamic_cast<ColorParam*>(p) ) {
        return QJsonValue( cp->getValueAtTime(time, dim) );
    }
    return nullValue();
}

void
setKeyframeValue(NATRON_PYTHON_NAMESPACE::Param* p, const QJsonValue& value, double time, int dim)
{
    using namespace NATRON_PYTHON_NAMESPACE;
    if ( StringParamBase* s = dynamic_cast<StringParamBase*>(p) ) {
        s->setValueAtTime( value.toString(), time );
        return;
    }
    if ( BooleanParam* b = dynamic_cast<BooleanParam*>(p) ) {
        b->setValueAtTime( value.isBool() ? value.toBool() : (value.toDouble() != 0.), time );
        return;
    }
    if ( ChoiceParam* c = dynamic_cast<ChoiceParam*>(p) ) {
        c->setValueAtTime( toInt(value, QString::fromUtf8("choice")), time );
        return;
    }
    if ( IntParam* ip = dynamic_cast<IntParam*>(p) ) {
        ip->setValueAtTime( toInt(value, QString::fromUtf8("int")), time, dim );
        return;
    }
    if ( DoubleParam* dp = dynamic_cast<DoubleParam*>(p) ) {
        dp->setValueAtTime( toDouble(value, QString::fromUtf8("double")), time, dim );
        return;
    }
    if ( ColorParam* cp = dynamic_cast<ColorParam*>(p) ) {
        cp->setValueAtTime( toDouble(value, QString::fromUtf8("color")), time, dim );
        return;
    }
    throw McpToolError(QString::fromUtf8("parameter of type ") + typeNameOf(p) + QString::fromUtf8(" cannot be animated"));
}

QJsonObject
dumpParam(NATRON_PYTHON_NAMESPACE::Param* p)
{
    using namespace NATRON_PYTHON_NAMESPACE;
    QJsonObject info;
    info.insert(QString::fromUtf8("type"), typeNameOf(p));
    info.insert(QString::fromUtf8("label"), p->getLabel());
    int dims = p->getNumDimensions();
    if (dims < 1) {
        dims = 1;
    }
    info.insert(QString::fromUtf8("dimensions"), dims);
    info.insert(QString::fromUtf8("value"), paramValue(p));
    if ( AnimatedParam* ap = dynamic_cast<AnimatedParam*>(p) ) {
        info.insert(QString::fromUtf8("animated"), ap->getIsAnimated(0));
        bool hasRet = false;
        info.insert(QString::fromUtf8("expression"), ap->getExpression(0, &hasRet));
    }
    info.insert(QString::fromUtf8("visible"), p->getIsVisible());
    info.insert(QString::fromUtf8("enabled"), p->getIsEnabled(0));
    return info;
}

QJsonObject
nodeInputs(const NodePtr& node)
{
    QJsonObject inputs;
    if (!node) {
        return inputs;
    }
    const int count = node->getNInputs();
    for (int i = 0; i < count; ++i) {
        NodePtr in = node->getRealInput(i);
        const QString key = QString::number(i);
        if (in) {
            inputs.insert(key, QString::fromStdString( in->getScriptName_mt_safe() ));
        } else {
            inputs.insert(key, nullValue());
        }
    }
    return inputs;
}

QJsonValue
nodePosition(const NodePtr& node)
{
    QJsonArray arr;
    if (node) {
        double x = 0., y = 0.;
        node->getPosition(&x, &y);
        arr.append(x);
        arr.append(y);
    } else {
        arr.append(0.);
        arr.append(0.);
    }
    return QJsonValue(arr);
}

QJsonObject
nodeSummary(const NodePtr& node)
{
    QJsonObject o;
    if (!node) {
        return o;
    }
    o.insert(QString::fromUtf8("script_name"), QString::fromStdString( node->getScriptName_mt_safe() ));
    o.insert(QString::fromUtf8("plugin_id"), QString::fromStdString( node->getPluginID() ));
    o.insert(QString::fromUtf8("label"), QString::fromStdString( node->getLabel_mt_safe() ));
    o.insert(QString::fromUtf8("inputs"), nodeInputs(node));
    o.insert(QString::fromUtf8("position"), nodePosition(node));
    return o;
}

NATRON_PYTHON_NAMESPACE::Param*
nodeParam(const NodePtr& node, const QString& name)
{
    if (!node) {
        return 0;
    }
    return wrapKnob( node->getKnobByName( name.toStdString() ) );
}

QJsonObject
opNodeCreate(const QJsonObject& args)
{
    const QString pluginId = requireString(args, "plugin_id");
    if ( pluginId.trimmed().isEmpty() ) {
        throw McpToolError(QString::fromUtf8("plugin_id must not be empty"));
    }
    AppInstancePtr appInst = currentApp();
    NATRON_PYTHON_NAMESPACE::App app(appInst);
    bool asReader = optionalBool(args, "as_reader", false);
    bool asWriter = optionalBool(args, "as_writer", false);
    NATRON_PYTHON_NAMESPACE::Effect* eff = 0;
    if (asReader) {
        eff = app.createReader(pluginId);
    } else if (asWriter) {
        eff = app.createWriter(pluginId);
    } else {
        eff = app.createNode(pluginId);
    }
    if (!eff) {
        throw McpToolError(QString::fromUtf8("createNode failed: ") + pluginId);
    }
    NodePtr node = eff->getInternalNode();
    QJsonObject out;
    out.insert(QString::fromUtf8("script_name"), eff->getScriptName());
    out.insert(QString::fromUtf8("plugin_id"), eff->getPluginID());
    // Optional creation props: only "label" is portable across all node types.
    const QJsonValue propsVal = args.value(QString::fromUtf8("props"));
    if ( propsVal.isObject() ) {
        const QJsonValue label = propsVal.toObject().value(QString::fromUtf8("label"));
        if ( label.isString() && node ) {
            node->setLabel( label.toString().toStdString() );
            out.insert(QString::fromUtf8("script_name"), QString::fromStdString( node->getScriptName_mt_safe() ));
        }
    }
    delete eff;
    return out;
}

QJsonObject
opNodeGet(const QJsonObject& args)
{
    const QString name = requireString(args, "node");
    NodePtr node = findNode(currentApp(), name);
    QJsonObject out = nodeSummary(node);
    QJsonObject knobs;
    const std::vector<KnobIPtr>& knobList = node->getKnobs();
    for (std::size_t i = 0; i < knobList.size(); ++i) {
        ParamPtr p( wrapKnob(knobList[i]) );
        if (!p) {
            continue;
        }
        const QString pname = p->getScriptName();
        if ( pname.isEmpty() ) {
            continue;
        }
        knobs.insert(pname, dumpParam(p.get()));
    }
    out.insert(QString::fromUtf8("knobs"), knobs);
    return out;
}

QJsonObject
opKnobsGet(const QJsonObject& args)
{
    const QString name = requireString(args, "node");
    const QString filter = args.value(QString::fromUtf8("filter")).toString();
    NodePtr node = findNode(currentApp(), name);
    QJsonObject knobs;
    const std::vector<KnobIPtr>& knobList = node->getKnobs();
    for (std::size_t i = 0; i < knobList.size(); ++i) {
        ParamPtr p( wrapKnob(knobList[i]) );
        if (!p) {
            continue;
        }
        const QString pname = p->getScriptName();
        if ( pname.isEmpty() ) {
            continue;
        }
        if ( !filter.isEmpty() && !pname.toLower().contains( filter.toLower() ) ) {
            continue;
        }
        knobs.insert(pname, dumpParam(p.get()));
    }
    QJsonObject out;
    out.insert(QString::fromUtf8("node"), name);
    out.insert(QString::fromUtf8("knobs"), knobs);
    return out;
}

QJsonObject
opKnobsSet(const QJsonObject& args)
{
    const QString name = requireString(args, "node");
    const QJsonValue valuesVal = args.value(QString::fromUtf8("values"));
    if ( !valuesVal.isObject() ) {
        throw McpToolError(QString::fromUtf8("missing required arg(s): values"));
    }
    NodePtr node = findNode(currentApp(), name);
    const QJsonObject values = valuesVal.toObject();
    QJsonArray setOk;
    QJsonObject errors;
    for (QJsonObject::const_iterator it = values.begin(); it != values.end(); ++it) {
        ParamPtr p( nodeParam(node, it.key()) );
        if (!p) {
            errors.insert(it.key(), QString::fromUtf8("no such knob"));
            continue;
        }
        try {
            setParamValue(p.get(), it.value());
            setOk.append(it.key());
        } catch (const std::exception& e) {
            errors.insert(it.key(), QString::fromUtf8(e.what()));
        }
    }
    QJsonObject out;
    out.insert(QString::fromUtf8("set"), setOk);
    out.insert(QString::fromUtf8("errors"), errors);
    return out;
}

QJsonObject
opNodeDelete(const QJsonObject& args)
{
    const QString name = requireString(args, "node");
    NodePtr node = findNode(currentApp(), name);
    // GUI sessions default to auto_reconnect=false (see the old bridge).
    const bool autoReconnect = optionalBool(args, "auto_reconnect", false);
    node->destroyNode(false, autoReconnect);
    QJsonObject out;
    out.insert(QString::fromUtf8("deleted"), name);
    return out;
}

QJsonObject
opNodeConnect(const QJsonObject& args)
{
    const QString nodeName = requireString(args, "node");
    const QString inputNodeName = requireString(args, "input_node");
    const int inputIndex = toInt(args.value(QString::fromUtf8("input_index")), QString::fromUtf8("input_index"));
    AppInstancePtr appInst = currentApp();
    NodePtr target = findNode(appInst, nodeName);
    NodePtr src = findNode(appInst, inputNodeName);
    const Node::CanConnectInputReturnValue ret = target->canConnectInput(src, inputIndex);
    const bool can = (ret == Node::eCanConnectInput_ok)
                     || (ret == Node::eCanConnectInput_differentFPS)
                     || (ret == Node::eCanConnectInput_differentPars);
    if (!can) {
        throw McpToolError(QString::fromUtf8("connectInput(%1) failed (canConnectInput false?)").arg(inputIndex));
    }
    if ( !target->connectInput(src, inputIndex) ) {
        throw McpToolError(QString::fromUtf8("connectInput(%1) failed").arg(inputIndex));
    }
    QJsonArray connected;
    connected.append(nodeName);
    connected.append(inputIndex);
    connected.append(inputNodeName);
    QJsonObject out;
    out.insert(QString::fromUtf8("connected"), connected);
    return out;
}

QJsonObject
opNodeDisconnect(const QJsonObject& args)
{
    const QString nodeName = requireString(args, "node");
    const int inputIndex = toInt(args.value(QString::fromUtf8("input_index")), QString::fromUtf8("input_index"));
    NodePtr target = findNode(currentApp(), nodeName);
    target->disconnectInput(inputIndex);
    QJsonArray disconnected;
    disconnected.append(nodeName);
    disconnected.append(inputIndex);
    QJsonObject out;
    out.insert(QString::fromUtf8("disconnected"), disconnected);
    return out;
}

QJsonObject
opNodePositionSet(const QJsonObject& args)
{
    const QString nodeName = requireString(args, "node");
    const double x = toDouble(args.value(QString::fromUtf8("x")), QString::fromUtf8("x"));
    const double y = toDouble(args.value(QString::fromUtf8("y")), QString::fromUtf8("y"));
    NodePtr target = findNode(currentApp(), nodeName);
    target->setPosition(x, y);
    QJsonArray pos;
    pos.append(x);
    pos.append(y);
    QJsonObject out;
    out.insert(QString::fromUtf8("position"), pos);
    return out;
}

QJsonObject
opParamExpressionSet(const QJsonObject& args)
{
    const QString nodeName = requireString(args, "node");
    const QString paramName = requireString(args, "param");
    const QString expression = requireString(args, "expression");
    const int dimension = optionalInt(args, "dimension", 0);
    bool hasRet = false;
    const QJsonValue hasRetVal = args.value(QString::fromUtf8("has_ret"));
    if ( !hasRetVal.isUndefined() && !hasRetVal.isNull() ) {
        hasRet = hasRetVal.toBool();
    } else {
        hasRet = expression.contains(QString::fromUtf8("ret")) && expression.contains(QString::fromUtf8("="));
    }
    NodePtr node = findNode(currentApp(), nodeName);
    ParamPtr p( nodeParam(node, paramName) );
    if (!p) {
        throw McpToolError(QString::fromUtf8("no such knob: ") + paramName);
    }
    NATRON_PYTHON_NAMESPACE::AnimatedParam* ap = dynamic_cast<NATRON_PYTHON_NAMESPACE::AnimatedParam*>(p.get());
    if (!ap) {
        throw McpToolError(QString::fromUtf8("knob is not animatable: ") + paramName);
    }
    if ( !ap->setExpression(expression, hasRet, dimension) ) {
        throw McpToolError(QString::fromUtf8("setExpression failed on %1.%2").arg(nodeName, paramName));
    }
    QJsonObject out;
    out.insert(QString::fromUtf8("expression"), expression);
    out.insert(QString::fromUtf8("has_ret"), hasRet);
    return out;
}

QJsonObject
opParamExpressionGet(const QJsonObject& args)
{
    const QString nodeName = requireString(args, "node");
    const QString paramName = requireString(args, "param");
    const int dimension = optionalInt(args, "dimension", 0);
    NodePtr node = findNode(currentApp(), nodeName);
    ParamPtr p( nodeParam(node, paramName) );
    if (!p) {
        throw McpToolError(QString::fromUtf8("no such knob: ") + paramName);
    }
    QJsonObject out;
    NATRON_PYTHON_NAMESPACE::AnimatedParam* ap = dynamic_cast<NATRON_PYTHON_NAMESPACE::AnimatedParam*>(p.get());
    if (ap) {
        bool hasRet = false;
        out.insert(QString::fromUtf8("expression"), ap->getExpression(dimension, &hasRet));
    } else {
        out.insert(QString::fromUtf8("expression"), nullValue());
    }
    return out;
}

QJsonObject
opParamKeyframeSet(const QJsonObject& args)
{
    const QString nodeName = requireString(args, "node");
    const QString paramName = requireString(args, "param");
    const double time = toDouble(args.value(QString::fromUtf8("time")), QString::fromUtf8("time"));
    const QJsonValue value = args.value(QString::fromUtf8("value"));
    if ( value.isUndefined() ) {
        throw McpToolError(QString::fromUtf8("missing required arg(s): value"));
    }
    const int dimension = optionalInt(args, "dimension", 0);
    NodePtr node = findNode(currentApp(), nodeName);
    ParamPtr p( nodeParam(node, paramName) );
    if (!p) {
        throw McpToolError(QString::fromUtf8("no such knob: ") + paramName);
    }
    setKeyframeValue(p.get(), value, time, dimension);
    QJsonObject kf;
    kf.insert(QString::fromUtf8("time"), time);
    kf.insert(QString::fromUtf8("value"), value);
    kf.insert(QString::fromUtf8("dimension"), dimension);
    QJsonObject out;
    out.insert(QString::fromUtf8("keyframe"), kf);
    return out;
}

QJsonObject
opParamKeyframeRemove(const QJsonObject& args)
{
    const QString nodeName = requireString(args, "node");
    const QString paramName = requireString(args, "param");
    const double time = toDouble(args.value(QString::fromUtf8("time")), QString::fromUtf8("time"));
    const int dimension = optionalInt(args, "dimension", 0);
    NodePtr node = findNode(currentApp(), nodeName);
    ParamPtr p( nodeParam(node, paramName) );
    if (!p) {
        throw McpToolError(QString::fromUtf8("no such knob: ") + paramName);
    }
    NATRON_PYTHON_NAMESPACE::AnimatedParam* ap = dynamic_cast<NATRON_PYTHON_NAMESPACE::AnimatedParam*>(p.get());
    if (!ap) {
        throw McpToolError(QString::fromUtf8("no keyframe removal API on this param"));
    }
    ap->deleteValueAtTime(time, dimension);
    QJsonObject removed;
    removed.insert(QString::fromUtf8("time"), time);
    removed.insert(QString::fromUtf8("dimension"), dimension);
    QJsonObject out;
    out.insert(QString::fromUtf8("removed"), removed);
    return out;
}

QJsonObject
opParamAnimatedGet(const QJsonObject& args)
{
    const QString nodeName = requireString(args, "node");
    const QString paramName = requireString(args, "param");
    const int dimension = optionalInt(args, "dimension", 0);
    NodePtr node = findNode(currentApp(), nodeName);
    ParamPtr p( nodeParam(node, paramName) );
    if (!p) {
        throw McpToolError(QString::fromUtf8("no such knob: ") + paramName);
    }
    QJsonObject out;
    NATRON_PYTHON_NAMESPACE::AnimatedParam* ap = dynamic_cast<NATRON_PYTHON_NAMESPACE::AnimatedParam*>(p.get());
    if (ap) {
        out.insert(QString::fromUtf8("animated"), ap->getIsAnimated(dimension));
    } else {
        out.insert(QString::fromUtf8("animated"), nullValue());
    }
    return out;
}

QJsonObject
opParamKeyframesGet(const QJsonObject& args)
{
    const QString nodeName = requireString(args, "node");
    const QString paramName = requireString(args, "param");
    const int dimension = optionalInt(args, "dimension", 0);
    NodePtr node = findNode(currentApp(), nodeName);
    ParamPtr p( nodeParam(node, paramName) );
    if (!p) {
        throw McpToolError(QString::fromUtf8("no such knob: ") + paramName);
    }
    QJsonObject out;
    QJsonArray keys;
    NATRON_PYTHON_NAMESPACE::AnimatedParam* ap = dynamic_cast<NATRON_PYTHON_NAMESPACE::AnimatedParam*>(p.get());
    if (!ap) {
        out.insert(QString::fromUtf8("keyframes"), keys);
        out.insert(QString::fromUtf8("count"), nullValue());
        out.insert(QString::fromUtf8("note"), QString::fromUtf8("getNumKeys unavailable on this param type"));
        return out;
    }
    const int n = ap->getNumKeys(dimension);
    for (int i = 0; i < n; ++i) {
        double t = 0.;
        QJsonObject k;
        k.insert(QString::fromUtf8("index"), i);
        if ( ap->getKeyTime(i, dimension, &t) ) {
            k.insert(QString::fromUtf8("time"), t);
            k.insert(QString::fromUtf8("value"), paramValueAtTime(p.get(), t, dimension));
        } else {
            k.insert(QString::fromUtf8("time"), nullValue());
            k.insert(QString::fromUtf8("value"), nullValue());
        }
        keys.append(k);
    }
    out.insert(QString::fromUtf8("keyframes"), keys);
    out.insert(QString::fromUtf8("count"), n);
    out.insert(QString::fromUtf8("note"), nullValue());
    return out;
}

QJsonObject
opPluginsSearch(const QJsonObject& args)
{
    const QString filter = args.value(QString::fromUtf8("filter")).toString();
    const int limit = optionalInt(args, "limit", 200);
    std::list<std::string> ids;
    if ( filter.isEmpty() ) {
        ids = appPTR->getPluginIDs();
    } else {
        ids = appPTR->getPluginIDs( filter.toStdString() );
    }
    QJsonArray out;
    const int maxCount = qMax(0, limit);
    int i = 0;
    for (std::list<std::string>::const_iterator it = ids.begin(); it != ids.end(); ++it, ++i) {
        if (i >= maxCount) {
            break;
        }
        out.append( QString::fromStdString(*it) );
    }
    QJsonObject res;
    res.insert(QString::fromUtf8("plugins"), out);
    res.insert(QString::fromUtf8("total"), (int)ids.size());
    return res;
}

QJsonObject
opLayersList(const QJsonObject& args)
{
    Q_UNUSED(args);
    AppInstancePtr appInst = currentApp();
    QJsonArray views;
    const std::vector<std::string>& names = appInst->getProject()->getProjectViewNames();
    for (std::size_t i = 0; i < names.size(); ++i) {
        views.append( QString::fromStdString(names[i]) );
    }
    QJsonObject out;
    out.insert(QString::fromUtf8("views"), views);
    out.insert(QString::fromUtf8("note"), QString::fromUtf8("project custom layers listed via layers_list_project"));
    return out;
}

bool
projectParamValue(const AppInstancePtr& appInst, const QString& name, QJsonValue* out)
{
    if (!appInst || !appInst->getProject()) {
        return false;
    }
    KnobIPtr knob = appInst->getProject()->getKnobByName( name.toStdString() );
    if (!knob) {
        return false;
    }
    ParamPtr p( wrapKnob(knob) );
    if (!p) {
        return false;
    }
    *out = paramValue(p.get());
    return true;
}

QJsonObject
opProjectInfo(const QJsonObject& args)
{
    Q_UNUSED(args);
    AppInstancePtr appInst = currentApp();
    QJsonObject out;
    static const char* names[] = { "frameRange", "playbackFrameRange", "frameStep", "format", "fps", "projectPath" };
    for (std::size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        QJsonValue v;
        if ( projectParamValue(appInst, QString::fromUtf8(names[i]), &v) ) {
            out.insert(QString::fromUtf8(names[i]), v);
        }
    }
    QJsonArray views;
    const std::vector<std::string>& viewNames = appInst->getProject()->getProjectViewNames();
    for (std::size_t i = 0; i < viewNames.size(); ++i) {
        views.append( QString::fromStdString(viewNames[i]) );
    }
    out.insert(QString::fromUtf8("views"), views);
    out.insert(QString::fromUtf8("node_count"), (int)allNodes(appInst).size());
    return out;
}

QJsonObject
opProjectSetSettings(const QJsonObject& args)
{
    const QJsonValue settingsVal = args.value(QString::fromUtf8("settings"));
    if ( !settingsVal.isObject() ) {
        throw McpToolError(QString::fromUtf8("missing required arg(s): settings"));
    }
    AppInstancePtr appInst = currentApp();
    const QJsonObject settings = settingsVal.toObject();
    QJsonArray changed;
    QJsonObject errors;
    for (QJsonObject::const_iterator it = settings.begin(); it != settings.end(); ++it) {
        KnobIPtr knob = appInst->getProject()->getKnobByName( it.key().toStdString() );
        if (!knob) {
            errors.insert(it.key(), QString::fromUtf8("no such project param"));
            continue;
        }
        ParamPtr p( wrapKnob(knob) );
        if (!p) {
            errors.insert(it.key(), QString::fromUtf8("no such project param"));
            continue;
        }
        try {
            setParamValue(p.get(), it.value());
            changed.append(it.key());
        } catch (const std::exception& e) {
            errors.insert(it.key(), QString::fromUtf8(e.what()));
        }
    }
    QJsonObject out;
    out.insert(QString::fromUtf8("changed"), changed);
    out.insert(QString::fromUtf8("errors"), errors);
    return out;
}

QJsonObject
opProjectSave(const QJsonObject& args)
{
    const QString path = requireString(args, "path");
    AppInstancePtr appInst = currentApp();
    NATRON_PYTHON_NAMESPACE::App app(appInst);
    bool ok = false;
    try {
        ok = app.saveProject(path);
    } catch (...) {
        ok = false;
    }
    QJsonObject out;
    out.insert(QString::fromUtf8("saved"), ok);
    out.insert(QString::fromUtf8("path"), path);
    return out;
}

QJsonObject
opProjectLoad(const QJsonObject& args)
{
    const QString path = requireString(args, "path");
    AppInstancePtr appInst = currentApp();
    NATRON_PYTHON_NAMESPACE::App app(appInst);
    NATRON_PYTHON_NAMESPACE::App* newApp = 0;
    try {
        newApp = app.loadProject(path);
    } catch (const std::exception& e) {
        QJsonObject out;
        out.insert(QString::fromUtf8("loaded"), false);
        out.insert(QString::fromUtf8("error"), QString::fromUtf8(e.what()));
        return out;
    }
    QJsonObject out;
    if (!newApp) {
        out.insert(QString::fromUtf8("loaded"), false);
        out.insert(QString::fromUtf8("path"), path);
        out.insert(QString::fromUtf8("error"), QString::fromUtf8("failed to load project"));
        return out;
    }
    delete newApp;
    out.insert(QString::fromUtf8("loaded"), true);
    out.insert(QString::fromUtf8("path"), path);
    return out;
}

QJsonObject
opProjectNew(const QJsonObject& args)
{
    Q_UNUSED(args);
    AppInstancePtr appInst = currentApp();
    NATRON_PYTHON_NAMESPACE::App app(appInst);
    QJsonObject out;
    // Natron's resetProject pops a modal "Save changes?" dialog when the
    // project is dirty. Silently saving to a scratch file first marks the
    // project up-to-date so the dialog never appears (same as the bridge).
    const QString scratchDir = QDir(QDir::tempPath()).filePath(QString::fromUtf8("natron-mcp"));
    QDir().mkpath(scratchDir);
    const QString scratch = QDir(scratchDir).filePath(
        QString::fromUtf8("pre-reset-scratch-%1.ntp").arg(QDateTime::currentMSecsSinceEpoch()) );
    try {
        const bool ok = app.saveProject(scratch);
        out.insert(QString::fromUtf8("pre_saved_to"), ok ? QJsonValue(scratch) : nullValue());
    } catch (const std::exception& e) {
        out.insert(QString::fromUtf8("pre_save_error"), QString::fromUtf8(e.what()));
    }
    try {
        app.resetProject();
    } catch (...) {
    }
    out.insert(QString::fromUtf8("reset"), true);
    return out;
}

QJsonObject
opExecPython(const QJsonObject& args)
{
    const QString code = requireString(args, "code");
    bool useGate = true;
    const QJsonValue gateVal = args.value(QString::fromUtf8("gate"));
    if ( !gateVal.isUndefined() && !gateVal.isNull() ) {
        useGate = gateVal.toBool(true);
    }
    return mcpExecPython(code, useGate);
}

// ---------------------------------------------------------------------------
// render tasks
// ---------------------------------------------------------------------------

struct RenderTask
{
    QString taskId;
    QString op;
    QString writeNode;
    int first;
    int last;
    int step;
    double started;
    QString state;
};

QMap<QString, RenderTask> g_tasks;

QJsonObject
taskToJson(const RenderTask& t)
{
    QJsonObject o;
    o.insert(QString::fromUtf8("task_id"), t.taskId);
    o.insert(QString::fromUtf8("op"), t.op);
    o.insert(QString::fromUtf8("write_node"), t.writeNode);
    o.insert(QString::fromUtf8("first"), t.first);
    o.insert(QString::fromUtf8("last"), t.last);
    o.insert(QString::fromUtf8("step"), t.step);
    o.insert(QString::fromUtf8("started"), t.started);
    o.insert(QString::fromUtf8("state"), t.state);
    return o;
}

QJsonObject
opRenderStart(const QJsonObject& args)
{
    const QString writeNode = requireString(args, "write_node");
    const int first = toInt(args.value(QString::fromUtf8("first")), QString::fromUtf8("first"));
    const int last = toInt(args.value(QString::fromUtf8("last")), QString::fromUtf8("last"));
    const int step = optionalInt(args, "step", 1);
    AppInstancePtr appInst = currentApp();
    NodePtr node = findNode(appInst, writeNode);

    OutputEffectInstancePtr writer = std::dynamic_pointer_cast<OutputEffectInstance>( node->getEffectInstance() );
    if (!writer || !writer->isOutput()) {
        throw McpToolError(QString::fromUtf8("not an output/write node: ") + writeNode);
    }

    RenderTask t;
    t.taskId = QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-')).left(12);
    t.op = QString::fromUtf8("render");
    t.writeNode = writeNode;
    t.first = first;
    t.last = last;
    t.step = step;
    t.started = (double)QDateTime::currentMSecsSinceEpoch() / 1000.0;
    t.state = QString::fromUtf8("working");
    g_tasks.insert(t.taskId, t);

    AppInstance::RenderWork w;
    w.writer = writer.get();
    w.firstFrame = first;
    w.lastFrame = last;
    w.frameStep = step;
    w.useRenderStats = false;
    std::list<AppInstance::RenderWork> works;
    works.push_back(w);
    try {
        appInst->startWritersRendering(false, works);
    } catch (...) {
        g_tasks[t.taskId].state = QString::fromUtf8("failed");
        g_tasks.remove(t.taskId);
        throw;
    }

    QJsonObject out;
    out.insert(QString::fromUtf8("task_id"), t.taskId);
    out.insert(QString::fromUtf8("state"), QString::fromUtf8("working"));
    out.insert(QString::fromUtf8("note"), QString::fromUtf8("render queued (non-blocking); poll render.status"));
    return out;
}

QJsonObject
opRenderStatus(const QJsonObject& args)
{
    const QString taskId = requireString(args, "task_id");
    if ( !g_tasks.contains(taskId) ) {
        throw McpToolError(QString::fromUtf8("unknown task: ") + taskId);
    }
    return taskToJson( g_tasks.value(taskId) );
}

QJsonObject
opTasksList(const QJsonObject& args)
{
    Q_UNUSED(args);
    QJsonArray arr;
    for (QMap<QString, RenderTask>::const_iterator it = g_tasks.begin(); it != g_tasks.end(); ++it) {
        arr.append( taskToJson(it.value()) );
    }
    QJsonObject out;
    out.insert(QString::fromUtf8("tasks"), arr);
    return out;
}

// ---------------------------------------------------------------------------
// modal dialogs
// ---------------------------------------------------------------------------

QString
buttonText(QPushButton* b)
{
    if (!b) {
        return QString();
    }
    QString t = b->text();
    t.remove(QLatin1Char('&'));
    return t.trimmed();
}

struct ModalInfo
{
    QWidget* widget;
    QString title;
    QStringList buttons;

    ModalInfo()
        : widget(0)
    {}
};

ModalInfo
activeModal()
{
    ModalInfo info;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QWidget* w = QApplication::activeModalWidget();
#else
    QWidget* w = QApplication::activeModalWidget();
#endif
    if (!w) {
        return info;
    }
    info.widget = w;
    info.title = w->windowTitle();
    const QList<QPushButton*> buttons = w->findChildren<QPushButton*>();
    for (int i = 0; i < buttons.size(); ++i) {
        const QString t = buttonText(buttons[i]);
        if ( !t.isEmpty() ) {
            info.buttons.append(t);
        }
    }
    return info;
}

} // anonymous namespace

QJsonObject
instanceInfo(const QString& sessionId)
{
    QJsonObject info;
    info.insert(QString::fromUtf8("version"), QString::fromUtf8(NATRON_VERSION_STRING));
    info.insert(QString::fromUtf8("developmentstatus"), QString::fromUtf8(NATRON_DEVELOPMENT_STATUS));
    info.insert(QString::fromUtf8("plugin_count"), (int)appPTR->getPluginIDs().size());

    QJsonValue projectPath;
    AppInstancePtr appInst = appPTR->getTopLevelInstance();
    if (!appInst) {
        appInst = appPTR->getAppInstance(0);
    }
    if ( appInst && projectParamValue(appInst, QString::fromUtf8("projectPath"), &projectPath) ) {
        info.insert(QString::fromUtf8("project_path"), projectPath);
    } else {
        info.insert(QString::fromUtf8("project_path"), QJsonValue(QJsonValue::Null));
    }
    info.insert(QString::fromUtf8("session_id"), sessionId);
    info.insert(QString::fromUtf8("mode"), QString::fromUtf8("gui"));
    return info;
}

QJsonObject
modalStatus()
{
    const ModalInfo info = activeModal();
    QJsonObject out;
    out.insert(QString::fromUtf8("modal_active"), info.widget != 0);
    if (info.widget) {
        out.insert(QString::fromUtf8("title"), info.title);
        QJsonArray buttons;
        for (int i = 0; i < info.buttons.size(); ++i) {
            buttons.append( info.buttons[i] );
        }
        out.insert(QString::fromUtf8("buttons"), buttons);
    } else {
        out.insert(QString::fromUtf8("title"), QJsonValue(QJsonValue::Null));
        out.insert(QString::fromUtf8("buttons"), QJsonArray());
    }
    return out;
}

QJsonObject
modalDismiss(const QString& action)
{
    const QString key = action.trimmed().toLower();
    QStringList keys;
    if (key == QLatin1String("discard")) {
        keys << QString::fromUtf8("discard") << QString::fromUtf8("don't save")
             << QString::fromUtf8("dont save") << QString::fromUtf8("no")
             << QString::fromUtf8("close without saving");
    } else if (key == QLatin1String("save")) {
        keys << QString::fromUtf8("save") << QString::fromUtf8("yes");
    } else if (key == QLatin1String("cancel")) {
        keys << QString::fromUtf8("cancel");
    } else if (key == QLatin1String("close")) {
        keys << QString::fromUtf8("close") << QString::fromUtf8("ok") << QString::fromUtf8("dismiss");
    } else {
        throw McpToolError(QString::fromUtf8("action must be one of: discard, save, cancel, close"));
    }

    QWidget* w = QApplication::activeModalWidget();
    QJsonObject out;
    if (!w) {
        out.insert(QString::fromUtf8("dismissed"), false);
        out.insert(QString::fromUtf8("modal_active"), false);
        return out;
    }
    const QString title = w->windowTitle();
    QPushButton* clicked = 0;
    const QList<QPushButton*> buttons = w->findChildren<QPushButton*>();
    for (int i = 0; i < buttons.size(); ++i) {
        const QString t = buttonText(buttons[i]).toLower();
        if ( t.isEmpty() ) {
            continue;
        }
        if (key == QLatin1String("save")
            && ( t.contains(QString::fromUtf8("discard"))
                 || t.contains(QString::fromUtf8("don't"))
                 || t.contains(QString::fromUtf8("dont"))
                 || t.contains(QString::fromUtf8("not save")) )) {
            continue;
        }
        for (int k = 0; k < keys.size(); ++k) {
            const QString kk = keys[k].toLower();
            if (t == kk || t.contains(kk)) {
                clicked = buttons[i];
                break;
            }
        }
        if (clicked) {
            break;
        }
    }
    if (!clicked) {
        w->close();
        out.insert(QString::fromUtf8("dismissed"), true);
        out.insert(QString::fromUtf8("method"), QString::fromUtf8("close"));
        out.insert(QString::fromUtf8("title"), title.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(title));
        return out;
    }
    clicked->click();
    out.insert(QString::fromUtf8("dismissed"), true);
    out.insert(QString::fromUtf8("method"), QString::fromUtf8("button"));
    out.insert(QString::fromUtf8("button"), buttonText(clicked));
    out.insert(QString::fromUtf8("title"), title.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(title));
    return out;
}

void
clearTasks()
{
    g_tasks.clear();
}

QJsonValue
call(const QString& tool, const QJsonObject& args, const QString& sessionId)
{
    if (tool == QLatin1String("session_info")) {
        return instanceInfo(sessionId);
    } else if (tool == QLatin1String("project_info")) {
        return opProjectInfo(args);
    } else if (tool == QLatin1String("project_set_settings")) {
        return opProjectSetSettings(args);
    } else if (tool == QLatin1String("project_save")) {
        return opProjectSave(args);
    } else if (tool == QLatin1String("project_load")) {
        return opProjectLoad(args);
    } else if (tool == QLatin1String("project_new")) {
        return opProjectNew(args);
    } else if (tool == QLatin1String("nodes_list")) {
        AppInstancePtr appInst = currentApp();
        const NodesList nodes = allNodes(appInst);
        QJsonArray arr;
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            arr.append( nodeSummary(*it) );
        }
        QJsonObject out;
        out.insert(QString::fromUtf8("nodes"), arr);
        return out;
    } else if (tool == QLatin1String("node_get")) {
        return opNodeGet(args);
    } else if (tool == QLatin1String("node_create")) {
        return opNodeCreate(args);
    } else if (tool == QLatin1String("node_create_reader")) {
        const QString filename = requireString(args, "filename");
        AppInstancePtr appInst = currentApp();
        NATRON_PYTHON_NAMESPACE::App app(appInst);
        NATRON_PYTHON_NAMESPACE::Effect* eff = app.createReader(filename);
        if (!eff) {
            throw McpToolError(QString::fromUtf8("createReader failed: ") + filename);
        }
        QJsonObject out;
        out.insert(QString::fromUtf8("script_name"), eff->getScriptName());
        out.insert(QString::fromUtf8("plugin_id"), eff->getPluginID());
        delete eff;
        return out;
    } else if (tool == QLatin1String("node_create_writer")) {
        const QString filename = requireString(args, "filename");
        AppInstancePtr appInst = currentApp();
        NATRON_PYTHON_NAMESPACE::App app(appInst);
        NATRON_PYTHON_NAMESPACE::Effect* eff = app.createWriter(filename);
        if (!eff) {
            throw McpToolError(QString::fromUtf8("createWriter failed: ") + filename);
        }
        QJsonObject out;
        out.insert(QString::fromUtf8("script_name"), eff->getScriptName());
        out.insert(QString::fromUtf8("plugin_id"), eff->getPluginID());
        delete eff;
        return out;
    } else if (tool == QLatin1String("node_delete")) {
        return opNodeDelete(args);
    } else if (tool == QLatin1String("node_connect")) {
        return opNodeConnect(args);
    } else if (tool == QLatin1String("node_disconnect")) {
        return opNodeDisconnect(args);
    } else if (tool == QLatin1String("node_position_set")) {
        return opNodePositionSet(args);
    } else if (tool == QLatin1String("knobs_get")) {
        return opKnobsGet(args);
    } else if (tool == QLatin1String("knobs_set")) {
        return opKnobsSet(args);
    } else if (tool == QLatin1String("param_expression_set")) {
        return opParamExpressionSet(args);
    } else if (tool == QLatin1String("param_expression_get")) {
        return opParamExpressionGet(args);
    } else if (tool == QLatin1String("param_keyframe_set")) {
        return opParamKeyframeSet(args);
    } else if (tool == QLatin1String("param_keyframe_remove")) {
        return opParamKeyframeRemove(args);
    } else if (tool == QLatin1String("param_animated_get")) {
        return opParamAnimatedGet(args);
    } else if (tool == QLatin1String("param_keyframes_get")) {
        return opParamKeyframesGet(args);
    } else if (tool == QLatin1String("plugins_search")) {
        return opPluginsSearch(args);
    } else if (tool == QLatin1String("layers_list")) {
        return opLayersList(args);
    } else if (tool == QLatin1String("exec_python")) {
        return opExecPython(args);
    } else if (tool == QLatin1String("render_start")) {
        return opRenderStart(args);
    } else if (tool == QLatin1String("render_status")) {
        return opRenderStatus(args);
    } else if (tool == QLatin1String("tasks_list")) {
        return opTasksList(args);
    } else if (tool == QLatin1String("session_modal_status")) {
        return modalStatus();
    } else if (tool == QLatin1String("session_modal_dismiss")) {
        return modalDismiss( args.value(QString::fromUtf8("action")).toString(QString::fromUtf8("discard")) );
    }
    throw McpToolError(QString::fromUtf8("unknown tool: ") + tool);
}

} // namespace McpTools

NATRON_NAMESPACE_EXIT
