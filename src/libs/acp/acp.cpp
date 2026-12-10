// This file is auto-generated (scripts/generate_cpp_from_schema.py). Do not edit manually.
#include "acp.h"

namespace Acp {

template<>
Utils::Result<RequestId> fromJson<RequestId>(const QJsonValue &val)
{
    if (val.isNull())
        return RequestId(std::monostate{});
    if (val.isDouble())
        return RequestId(static_cast<int>(val.toDouble()));
    if (val.isString())
        return RequestId(val.toString());
    return Utils::ResultError("Invalid RequestId");
}

QJsonValue toJsonValue(const RequestId &val)
{
    return std::visit([](const auto &v) -> QJsonValue {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::monostate>) {
            return QJsonValue(QJsonValue::Null);
        } else
        {
            return QVariant::fromValue(v).toJsonValue();
        }
    }, val);
}

template<>
Utils::Result<ElicitationRequestScope> fromJson<ElicitationRequestScope>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ElicitationRequestScope");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("requestId"))
        return Utils::ResultError("Missing required field: requestId");
    ElicitationRequestScope result;
    const auto res0 = fromJson<RequestId>("requestId", obj["requestId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._requestId = *res0;
    return result;
}

QJsonObject toJson(const ElicitationRequestScope &data)
{
    QJsonObject obj{{"requestId", toJsonValue(data._requestId)}};
    return obj;
}

template<>
Utils::Result<BooleanPropertySchema> fromJson<BooleanPropertySchema>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for BooleanPropertySchema");
    const QJsonObject obj = val.toObject();
    BooleanPropertySchema result;
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("default"))
        if (!obj["default"].isNull()) {
            result._default_ = obj.value("default").toBool();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const BooleanPropertySchema &data)
{
    QJsonObject obj;
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data._default_.has_value())
        obj.insert("default", *data._default_);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<IntegerPropertySchema> fromJson<IntegerPropertySchema>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for IntegerPropertySchema");
    const QJsonObject obj = val.toObject();
    IntegerPropertySchema result;
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("minimum"))
        if (!obj["minimum"].isNull()) {
            result._minimum = obj.value("minimum").toInt();
        }
    if (obj.contains("maximum"))
        if (!obj["maximum"].isNull()) {
            result._maximum = obj.value("maximum").toInt();
        }
    if (obj.contains("default"))
        if (!obj["default"].isNull()) {
            result._default_ = obj.value("default").toInt();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const IntegerPropertySchema &data)
{
    QJsonObject obj;
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data._minimum.has_value())
        obj.insert("minimum", *data._minimum);
    if (data._maximum.has_value())
        obj.insert("maximum", *data._maximum);
    if (data._default_.has_value())
        obj.insert("default", *data._default_);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<StringMultiSelectItems> fromJson<StringMultiSelectItems>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for StringMultiSelectItems");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("enum"))
        return Utils::ResultError("Missing required field: enum");
    if (!obj["enum"].isArray())
        return Utils::ResultError("Invalid type for field: enum");
    StringMultiSelectItems result;
    {
        const QJsonArray arr = obj["enum"].toArray();
        for (const QJsonValue &v : arr) {
            result._enum_.append(v.toString());
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const StringMultiSelectItems &data)
{
    QJsonObject obj;
    QJsonArray arr_enum_;
    for (const auto &v : data._enum_) arr_enum_.append(v);
    obj.insert("enum", arr_enum_);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<EnumOption> fromJson<EnumOption>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for EnumOption");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("const"))
        return Utils::ResultError("Missing required field: const");
    if (!obj["const"].isString())
        return Utils::ResultError("Invalid type for field: const");
    if (!obj.contains("title"))
        return Utils::ResultError("Missing required field: title");
    if (!obj["title"].isString())
        return Utils::ResultError("Invalid type for field: title");
    EnumOption result;
    result._const_ = obj.value("const").toString();
    result._title = obj.value("title").toString();
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const EnumOption &data)
{
    QJsonObject obj{
        {"const", data._const_},
        {"title", data._title}
    };
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<TitledMultiSelectItems> fromJson<TitledMultiSelectItems>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for TitledMultiSelectItems");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("anyOf"))
        return Utils::ResultError("Missing required field: anyOf");
    if (!obj["anyOf"].isArray())
        return Utils::ResultError("Invalid type for field: anyOf");
    TitledMultiSelectItems result;
    {
        const QJsonArray arr = obj["anyOf"].toArray();
        for (const QJsonValue &v : arr) {
            const auto res0 = fromJson<EnumOption>("anyOf", v);
            if (!res0)
                return Utils::ResultError(res0.error());
            result._anyOf.append(*res0);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const TitledMultiSelectItems &data)
{
    QJsonObject obj;
    QJsonArray arr_anyOf;
    for (const auto &v : data._anyOf) arr_anyOf.append(toJson(v));
    obj.insert("anyOf", arr_anyOf);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<MultiSelectItems> fromJson<MultiSelectItems>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid MultiSelectItems: expected object");
    const QString dispatchValue = val.toObject().value("type").toString();
    if (dispatchValue == "string") {
        const auto res0 = fromJson<StringMultiSelectItems>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        return MultiSelectItems(*res0);
    }
    if (dispatchValue.isEmpty()) {
        const auto res1 = fromJson<TitledMultiSelectItems>(val);
        if (!res1)
            return Utils::ResultError(res1.error());
        return MultiSelectItems(*res1);
    }
    return MultiSelectItems(val.toObject());  // open union: preserve unknown variants raw
}

QString dispatchValue(const MultiSelectItems &val)
{
    return std::visit([](const auto &v) -> QString {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, StringMultiSelectItems>) return "string";
        else if constexpr (std::is_same_v<T, QJsonObject>) return v.value("type").toString();
        return {};
    }, val);
}

QJsonObject toJson(const MultiSelectItems &val)
{
    QJsonObject obj = std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QJsonObject>) {
            return v;
        } else {
            return toJson(v);
        }
    }, val);
    if (const QString disc = dispatchValue(val); !disc.isEmpty())
        obj.insert("type", disc);
    return obj;
}

QJsonValue toJsonValue(const MultiSelectItems &val)
{
    return toJson(val);
}

template<>
Utils::Result<MultiSelectPropertySchema> fromJson<MultiSelectPropertySchema>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for MultiSelectPropertySchema");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("items"))
        return Utils::ResultError("Missing required field: items");
    MultiSelectPropertySchema result;
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("minItems"))
        if (!obj["minItems"].isNull()) {
            result._minItems = obj.value("minItems").toInt();
        }
    if (obj.contains("maxItems"))
        if (!obj["maxItems"].isNull()) {
            result._maxItems = obj.value("maxItems").toInt();
        }
    const auto res0 = fromJson<MultiSelectItems>("items", obj["items"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._items = *res0;
    if (obj.contains("default"))
        if (!obj["default"].isNull()) {
            result._default_ = obj.value("default").toArray();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const MultiSelectPropertySchema &data)
{
    QJsonObject obj{{"items", toJsonValue(data._items)}};
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data._minItems.has_value())
        obj.insert("minItems", *data._minItems);
    if (data._maxItems.has_value())
        obj.insert("maxItems", *data._maxItems);
    if (data._default_.has_value())
        obj.insert("default", *data._default_);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<NumberPropertySchema> fromJson<NumberPropertySchema>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for NumberPropertySchema");
    const QJsonObject obj = val.toObject();
    NumberPropertySchema result;
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("minimum"))
        if (!obj["minimum"].isNull()) {
            result._minimum = obj.value("minimum").toDouble();
        }
    if (obj.contains("maximum"))
        if (!obj["maximum"].isNull()) {
            result._maximum = obj.value("maximum").toDouble();
        }
    if (obj.contains("default"))
        if (!obj["default"].isNull()) {
            result._default_ = obj.value("default").toDouble();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const NumberPropertySchema &data)
{
    QJsonObject obj;
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data._minimum.has_value())
        obj.insert("minimum", *data._minimum);
    if (data._maximum.has_value())
        obj.insert("maximum", *data._maximum);
    if (data._default_.has_value())
        obj.insert("default", *data._default_);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

QString toString(StringFormat v)
{
    switch(v) {
        case StringFormat::email: return "email";
        case StringFormat::uri: return "uri";
        case StringFormat::date: return "date";
        case StringFormat::dateminustime: return "date-time";
    }
    return {};
}

template<>
Utils::Result<StringFormat> fromJson<StringFormat>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for StringFormat");
    const QString str = val.toString();
    if (str == "email") return StringFormat::email;
    if (str == "uri") return StringFormat::uri;
    if (str == "date") return StringFormat::date;
    if (str == "date-time") return StringFormat::dateminustime;
    return Utils::ResultError("Invalid StringFormat value: " + str);
}

QJsonValue toJsonValue(const StringFormat &v)
{
    return toString(v);
}

template<>
Utils::Result<StringPropertySchema> fromJson<StringPropertySchema>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for StringPropertySchema");
    const QJsonObject obj = val.toObject();
    StringPropertySchema result;
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("minLength"))
        if (!obj["minLength"].isNull()) {
            result._minLength = obj.value("minLength").toInt();
        }
    if (obj.contains("maxLength"))
        if (!obj["maxLength"].isNull()) {
            result._maxLength = obj.value("maxLength").toInt();
        }
    if (obj.contains("pattern"))
        if (!obj["pattern"].isNull()) {
            result._pattern = obj.value("pattern").toString();
        }
    if (obj.contains("format") && !obj["format"].isNull()) {
        const auto res0 = fromJson<StringFormat>("format", obj["format"]);
        if (!res0)
            return Utils::ResultError(res0.error());
        result._format = *res0;
    }
    if (obj.contains("default"))
        if (!obj["default"].isNull()) {
            result._default_ = obj.value("default").toString();
        }
    if (obj.contains("enum"))
        if (!obj["enum"].isNull()) {
            result._enum_ = obj.value("enum").toArray();
        }
    if (obj.contains("oneOf"))
        if (!obj["oneOf"].isNull()) {
            result._oneOf = obj.value("oneOf").toArray();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const StringPropertySchema &data)
{
    QJsonObject obj;
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data._minLength.has_value())
        obj.insert("minLength", *data._minLength);
    if (data._maxLength.has_value())
        obj.insert("maxLength", *data._maxLength);
    if (data._pattern.has_value())
        obj.insert("pattern", *data._pattern);
    if (data._format.has_value())
        obj.insert("format", toJsonValue(*data._format));
    if (data._default_.has_value())
        obj.insert("default", *data._default_);
    if (data._enum_.has_value())
        obj.insert("enum", *data._enum_);
    if (data._oneOf.has_value())
        obj.insert("oneOf", *data._oneOf);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ElicitationPropertySchema> fromJson<ElicitationPropertySchema>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid ElicitationPropertySchema: expected object");
    const QString dispatchValue = val.toObject().value("type").toString();
    if (dispatchValue == "string") {
        const auto res0 = fromJson<StringPropertySchema>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        return ElicitationPropertySchema(*res0);
    }
    else if (dispatchValue == "number") {
        const auto res1 = fromJson<NumberPropertySchema>(val);
        if (!res1)
            return Utils::ResultError(res1.error());
        return ElicitationPropertySchema(*res1);
    }
    else if (dispatchValue == "integer") {
        const auto res2 = fromJson<IntegerPropertySchema>(val);
        if (!res2)
            return Utils::ResultError(res2.error());
        return ElicitationPropertySchema(*res2);
    }
    else if (dispatchValue == "boolean") {
        const auto res3 = fromJson<BooleanPropertySchema>(val);
        if (!res3)
            return Utils::ResultError(res3.error());
        return ElicitationPropertySchema(*res3);
    }
    else if (dispatchValue == "array") {
        const auto res4 = fromJson<MultiSelectPropertySchema>(val);
        if (!res4)
            return Utils::ResultError(res4.error());
        return ElicitationPropertySchema(*res4);
    }
    if (dispatchValue.isEmpty())
        return Utils::ResultError("Invalid ElicitationPropertySchema: missing type");
    return ElicitationPropertySchema(val.toObject());  // open union: preserve unknown variants raw
}

QString dispatchValue(const ElicitationPropertySchema &val)
{
    return std::visit([](const auto &v) -> QString {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, StringPropertySchema>) return "string";
        else if constexpr (std::is_same_v<T, NumberPropertySchema>) return "number";
        else if constexpr (std::is_same_v<T, IntegerPropertySchema>) return "integer";
        else if constexpr (std::is_same_v<T, BooleanPropertySchema>) return "boolean";
        else if constexpr (std::is_same_v<T, MultiSelectPropertySchema>) return "array";
        else if constexpr (std::is_same_v<T, QJsonObject>) return v.value("type").toString();
        return {};
    }, val);
}

QJsonObject toJson(const ElicitationPropertySchema &val)
{
    QJsonObject obj = std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QJsonObject>) {
            return v;
        } else {
            return toJson(v);
        }
    }, val);
    obj.insert("type", dispatchValue(val));
    return obj;
}

QJsonValue toJsonValue(const ElicitationPropertySchema &val)
{
    return toJson(val);
}

QString toString(ElicitationSchemaType v)
{
    switch(v) {
        case ElicitationSchemaType::object: return "object";
    }
    return {};
}

template<>
Utils::Result<ElicitationSchemaType> fromJson<ElicitationSchemaType>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for ElicitationSchemaType");
    const QString str = val.toString();
    if (str == "object") return ElicitationSchemaType::object;
    return Utils::ResultError("Invalid ElicitationSchemaType value: " + str);
}

QJsonValue toJsonValue(const ElicitationSchemaType &v)
{
    return toString(v);
}

template<>
Utils::Result<ElicitationSchema> fromJson<ElicitationSchema>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ElicitationSchema");
    const QJsonObject obj = val.toObject();
    ElicitationSchema result;
    // "type": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("type")) {
            const auto typeRes0 = fromJson<ElicitationSchemaType>("type", obj["type"]);
            if (!typeRes0)
                return Utils::ResultError(typeRes0.error());
            result._type = *typeRes0;
        }
        return {};
    }();
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    if (obj.contains("properties") && obj["properties"].isObject()) {
        const QJsonObject mapObj_properties = obj["properties"].toObject();
        QMap<QString, ElicitationPropertySchema> map_properties;
        for (auto it = mapObj_properties.constBegin(); it != mapObj_properties.constEnd(); ++it) {
            const auto res0 = fromJson<ElicitationPropertySchema>("properties", it.value());
            if (!res0)
                return Utils::ResultError(res0.error());
            map_properties.insert(it.key(), *res0);
        }
        result._properties = map_properties;
    }
    if (obj.contains("required"))
        if (!obj["required"].isNull()) {
            result._required = obj.value("required").toArray();
        }
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ElicitationSchema &data)
{
    QJsonObject obj;
    if (data._type.has_value())
        obj.insert("type", toJsonValue(*data._type));
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data._properties.has_value()) {
        QJsonObject map_properties;
        for (auto it = data._properties->constBegin(); it != data._properties->constEnd(); ++it)
            map_properties.insert(it.key(), toJsonValue(it.value()));
        obj.insert("properties", map_properties);
    }
    if (data._required.has_value())
        obj.insert("required", *data._required);
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<> Utils::Result<SessionId> fromJson<SessionId>(const QJsonValue &val)
{
    if (!val.isString()) return Utils::ResultError("Expected string");
    return val.toString();
}

template<>
Utils::Result<ElicitationSessionScope> fromJson<ElicitationSessionScope>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ElicitationSessionScope");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    ElicitationSessionScope result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    // "toolCallId": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("toolCallId") && !obj["toolCallId"].isNull()) {
            const auto toolCallIdRes0 = fromJson<ToolCallId>("toolCallId", obj["toolCallId"]);
            if (!toolCallIdRes0)
                return Utils::ResultError(toolCallIdRes0.error());
            result._toolCallId = *toolCallIdRes0;
        }
        return {};
    }();
    return result;
}

QJsonObject toJson(const ElicitationSessionScope &data)
{
    QJsonObject obj{{"sessionId", data._sessionId}};
    if (data._toolCallId.has_value())
        obj.insert("toolCallId", *data._toolCallId);
    return obj;
}

template<>
Utils::Result<ElicitationFormMode> fromJson<ElicitationFormMode>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ElicitationFormMode");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("requestedSchema"))
        return Utils::ResultError("Missing required field: requestedSchema");
    if (!obj["requestedSchema"].isObject())
        return Utils::ResultError("Invalid type for field: requestedSchema");
    ElicitationFormMode result;
    const auto res0 = fromJson<ElicitationSchema>("requestedSchema", obj["requestedSchema"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._requestedSchema = *res0;
    {
        const QSet<QString> knownKeys{"requestedSchema"};
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!knownKeys.contains(it.key()))
                result._additionalProperties.insert(it.key(), it.value());
        }
    }
    return result;
}

QJsonObject toJson(const ElicitationFormMode &data)
{
    QJsonObject obj{{"requestedSchema", toJson(data._requestedSchema)}};
    for (auto it = data._additionalProperties.constBegin(); it != data._additionalProperties.constEnd(); ++it)
        obj.insert(it.key(), it.value());
    return obj;
}

template<>
Utils::Result<ElicitationUrlMode> fromJson<ElicitationUrlMode>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ElicitationUrlMode");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("elicitationId"))
        return Utils::ResultError("Missing required field: elicitationId");
    if (!obj["elicitationId"].isString())
        return Utils::ResultError("Invalid type for field: elicitationId");
    if (!obj.contains("url"))
        return Utils::ResultError("Missing required field: url");
    if (!obj["url"].isString())
        return Utils::ResultError("Invalid type for field: url");
    ElicitationUrlMode result;
    const auto res0 = fromJson<ElicitationId>("elicitationId", obj["elicitationId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._elicitationId = *res0;
    result._url = obj.value("url").toString();
    {
        const QSet<QString> knownKeys{"elicitationId", "url"};
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!knownKeys.contains(it.key()))
                result._additionalProperties.insert(it.key(), it.value());
        }
    }
    return result;
}

QJsonObject toJson(const ElicitationUrlMode &data)
{
    QJsonObject obj{
        {"elicitationId", data._elicitationId},
        {"url", data._url}
    };
    for (auto it = data._additionalProperties.constBegin(); it != data._additionalProperties.constEnd(); ++it)
        obj.insert(it.key(), it.value());
    return obj;
}

template<>
Utils::Result<CreateElicitationRequest> fromJson<CreateElicitationRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CreateElicitationRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("message"))
        return Utils::ResultError("Missing required field: message");
    if (!obj["message"].isString())
        return Utils::ResultError("Invalid type for field: message");
    CreateElicitationRequest result;
    result._message = obj.value("message").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    {
        const QSet<QString> knownKeys{"message", "_meta"};
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!knownKeys.contains(it.key()))
                result._additionalProperties.insert(it.key(), it.value());
        }
    }
    return result;
}

QJsonObject toJson(const CreateElicitationRequest &data)
{
    QJsonObject obj{{"message", data._message}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    for (auto it = data._additionalProperties.constBegin(); it != data._additionalProperties.constEnd(); ++it)
        obj.insert(it.key(), it.value());
    return obj;
}

template<>
Utils::Result<EnvVariable> fromJson<EnvVariable>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for EnvVariable");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    if (!obj.contains("value"))
        return Utils::ResultError("Missing required field: value");
    if (!obj["value"].isString())
        return Utils::ResultError("Invalid type for field: value");
    EnvVariable result;
    result._name = obj.value("name").toString();
    result._value = obj.value("value").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const EnvVariable &data)
{
    QJsonObject obj{
        {"name", data._name},
        {"value", data._value}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<CreateTerminalRequest> fromJson<CreateTerminalRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CreateTerminalRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("command"))
        return Utils::ResultError("Missing required field: command");
    if (!obj["command"].isString())
        return Utils::ResultError("Invalid type for field: command");
    CreateTerminalRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    result._command = obj.value("command").toString();
    if (obj.contains("args") && obj["args"].isArray()) {
        const QJsonArray arr = obj["args"].toArray();
        QStringList list_args;
        for (const QJsonValue &v : arr) {
            list_args.append(v.toString());
        }
        result._args = list_args;
    }
    if (obj.contains("env") && obj["env"].isArray()) {
        const QJsonArray arr = obj["env"].toArray();
        QList<EnvVariable> list_env;
        for (const QJsonValue &v : arr) {
            const auto res1 = fromJson<EnvVariable>("env", v);
            if (!res1)
                return Utils::ResultError(res1.error());
            list_env.append(*res1);
        }
        result._env = list_env;
    }
    if (obj.contains("cwd"))
        if (!obj["cwd"].isNull()) {
            result._cwd = obj.value("cwd").toString();
        }
    if (obj.contains("outputByteLimit"))
        if (!obj["outputByteLimit"].isNull()) {
            result._outputByteLimit = obj.value("outputByteLimit").toInt();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const CreateTerminalRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"command", data._command}
    };
    if (data._args.has_value()) {
        QJsonArray arr_args;
        for (const auto &v : *data._args) arr_args.append(v);
        obj.insert("args", arr_args);
    }
    if (data._env.has_value()) {
        QJsonArray arr_env;
        for (const auto &v : *data._env) arr_env.append(toJson(v));
        obj.insert("env", arr_env);
    }
    if (data._cwd.has_value())
        obj.insert("cwd", *data._cwd);
    if (data._outputByteLimit.has_value())
        obj.insert("outputByteLimit", *data._outputByteLimit);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<KillTerminalRequest> fromJson<KillTerminalRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for KillTerminalRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("terminalId"))
        return Utils::ResultError("Missing required field: terminalId");
    if (!obj["terminalId"].isString())
        return Utils::ResultError("Invalid type for field: terminalId");
    KillTerminalRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    const auto res1 = fromJson<TerminalId>("terminalId", obj["terminalId"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._terminalId = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const KillTerminalRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"terminalId", data._terminalId}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ReadTextFileRequest> fromJson<ReadTextFileRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ReadTextFileRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("path"))
        return Utils::ResultError("Missing required field: path");
    if (!obj["path"].isString())
        return Utils::ResultError("Invalid type for field: path");
    ReadTextFileRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    result._path = obj.value("path").toString();
    if (obj.contains("line"))
        if (!obj["line"].isNull()) {
            result._line = obj.value("line").toInt();
        }
    if (obj.contains("limit"))
        if (!obj["limit"].isNull()) {
            result._limit = obj.value("limit").toInt();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ReadTextFileRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"path", data._path}
    };
    if (data._line.has_value())
        obj.insert("line", *data._line);
    if (data._limit.has_value())
        obj.insert("limit", *data._limit);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ReleaseTerminalRequest> fromJson<ReleaseTerminalRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ReleaseTerminalRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("terminalId"))
        return Utils::ResultError("Missing required field: terminalId");
    if (!obj["terminalId"].isString())
        return Utils::ResultError("Invalid type for field: terminalId");
    ReleaseTerminalRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    const auto res1 = fromJson<TerminalId>("terminalId", obj["terminalId"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._terminalId = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ReleaseTerminalRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"terminalId", data._terminalId}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

QString toString(PermissionOptionKind v)
{
    switch(v) {
        case PermissionOptionKind::allow_once: return "allow_once";
        case PermissionOptionKind::allow_always: return "allow_always";
        case PermissionOptionKind::reject_once: return "reject_once";
        case PermissionOptionKind::reject_always: return "reject_always";
    }
    return {};
}

template<>
Utils::Result<PermissionOptionKind> fromJson<PermissionOptionKind>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for PermissionOptionKind");
    const QString str = val.toString();
    if (str == "allow_once") return PermissionOptionKind::allow_once;
    if (str == "allow_always") return PermissionOptionKind::allow_always;
    if (str == "reject_once") return PermissionOptionKind::reject_once;
    if (str == "reject_always") return PermissionOptionKind::reject_always;
    return Utils::ResultError("Invalid PermissionOptionKind value: " + str);
}

QJsonValue toJsonValue(const PermissionOptionKind &v)
{
    return toString(v);
}

template<>
Utils::Result<PermissionOption> fromJson<PermissionOption>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for PermissionOption");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("optionId"))
        return Utils::ResultError("Missing required field: optionId");
    if (!obj["optionId"].isString())
        return Utils::ResultError("Invalid type for field: optionId");
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    if (!obj.contains("kind"))
        return Utils::ResultError("Missing required field: kind");
    PermissionOption result;
    const auto res0 = fromJson<PermissionOptionId>("optionId", obj["optionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._optionId = *res0;
    result._name = obj.value("name").toString();
    const auto res1 = fromJson<PermissionOptionKind>("kind", obj["kind"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._kind = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const PermissionOption &data)
{
    QJsonObject obj{
        {"optionId", data._optionId},
        {"name", data._name},
        {"kind", toJsonValue(data._kind)}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

QString toString(Role v)
{
    switch(v) {
        case Role::assistant: return "assistant";
        case Role::user: return "user";
    }
    return {};
}

template<>
Utils::Result<Role> fromJson<Role>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for Role");
    const QString str = val.toString();
    if (str == "assistant") return Role::assistant;
    if (str == "user") return Role::user;
    return Utils::ResultError("Invalid Role value: " + str);
}

QJsonValue toJsonValue(const Role &v)
{
    return toString(v);
}

template<>
Utils::Result<Annotations> fromJson<Annotations>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for Annotations");
    const QJsonObject obj = val.toObject();
    Annotations result;
    if (obj.contains("audience"))
        if (!obj["audience"].isNull()) {
            result._audience = obj.value("audience").toArray();
        }
    if (obj.contains("lastModified"))
        if (!obj["lastModified"].isNull()) {
            result._lastModified = obj.value("lastModified").toString();
        }
    if (obj.contains("priority"))
        if (!obj["priority"].isNull()) {
            result._priority = obj.value("priority").toDouble();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const Annotations &data)
{
    QJsonObject obj;
    if (data._audience.has_value())
        obj.insert("audience", *data._audience);
    if (data._lastModified.has_value())
        obj.insert("lastModified", *data._lastModified);
    if (data._priority.has_value())
        obj.insert("priority", *data._priority);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AudioContent> fromJson<AudioContent>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AudioContent");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("data"))
        return Utils::ResultError("Missing required field: data");
    if (!obj["data"].isString())
        return Utils::ResultError("Invalid type for field: data");
    if (!obj.contains("mimeType"))
        return Utils::ResultError("Missing required field: mimeType");
    if (!obj["mimeType"].isString())
        return Utils::ResultError("Invalid type for field: mimeType");
    AudioContent result;
    // "annotations": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("annotations") && !obj["annotations"].isNull()) {
            const auto annotationsRes0 = fromJson<Annotations>("annotations", obj["annotations"]);
            if (!annotationsRes0)
                return Utils::ResultError(annotationsRes0.error());
            result._annotations = *annotationsRes0;
        }
        return {};
    }();
    result._data = obj.value("data").toString();
    result._mimeType = obj.value("mimeType").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const AudioContent &data)
{
    QJsonObject obj{
        {"data", data._data},
        {"mimeType", data._mimeType}
    };
    if (data._annotations.has_value())
        obj.insert("annotations", toJson(*data._annotations));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<BlobResourceContents> fromJson<BlobResourceContents>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for BlobResourceContents");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("blob"))
        return Utils::ResultError("Missing required field: blob");
    if (!obj["blob"].isString())
        return Utils::ResultError("Invalid type for field: blob");
    if (!obj.contains("uri"))
        return Utils::ResultError("Missing required field: uri");
    if (!obj["uri"].isString())
        return Utils::ResultError("Invalid type for field: uri");
    BlobResourceContents result;
    result._blob = obj.value("blob").toString();
    if (obj.contains("mimeType"))
        if (!obj["mimeType"].isNull()) {
            result._mimeType = obj.value("mimeType").toString();
        }
    result._uri = obj.value("uri").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const BlobResourceContents &data)
{
    QJsonObject obj{
        {"blob", data._blob},
        {"uri", data._uri}
    };
    if (data._mimeType.has_value())
        obj.insert("mimeType", *data._mimeType);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<TextResourceContents> fromJson<TextResourceContents>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for TextResourceContents");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("text"))
        return Utils::ResultError("Missing required field: text");
    if (!obj["text"].isString())
        return Utils::ResultError("Invalid type for field: text");
    if (!obj.contains("uri"))
        return Utils::ResultError("Missing required field: uri");
    if (!obj["uri"].isString())
        return Utils::ResultError("Invalid type for field: uri");
    TextResourceContents result;
    if (obj.contains("mimeType"))
        if (!obj["mimeType"].isNull()) {
            result._mimeType = obj.value("mimeType").toString();
        }
    result._text = obj.value("text").toString();
    result._uri = obj.value("uri").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const TextResourceContents &data)
{
    QJsonObject obj{
        {"text", data._text},
        {"uri", data._uri}
    };
    if (data._mimeType.has_value())
        obj.insert("mimeType", *data._mimeType);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<EmbeddedResourceResource> fromJson<EmbeddedResourceResource>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid EmbeddedResourceResource: expected object");
    const QJsonObject obj = val.toObject();
    if (obj.contains("text")) {
        const auto res0 = fromJson<TextResourceContents>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        return EmbeddedResourceResource(*res0);
    }
    if (obj.contains("blob")) {
        const auto res1 = fromJson<BlobResourceContents>(val);
        if (!res1)
            return Utils::ResultError(res1.error());
        return EmbeddedResourceResource(*res1);
    }
    return Utils::ResultError("Invalid EmbeddedResourceResource");
}

QString uri(const EmbeddedResourceResource &val)
{
    return std::visit([](const auto &v) -> QString { return v._uri; }, val);
}

QJsonObject toJson(const EmbeddedResourceResource &val)
{
    return std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QJsonObject>) {
            return v;
        } else {
            return toJson(v);
        }
    }, val);
}

QJsonValue toJsonValue(const EmbeddedResourceResource &val)
{
    return toJson(val);
}

template<>
Utils::Result<EmbeddedResource> fromJson<EmbeddedResource>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for EmbeddedResource");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("resource"))
        return Utils::ResultError("Missing required field: resource");
    EmbeddedResource result;
    // "annotations": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("annotations") && !obj["annotations"].isNull()) {
            const auto annotationsRes0 = fromJson<Annotations>("annotations", obj["annotations"]);
            if (!annotationsRes0)
                return Utils::ResultError(annotationsRes0.error());
            result._annotations = *annotationsRes0;
        }
        return {};
    }();
    const auto res0 = fromJson<EmbeddedResourceResource>("resource", obj["resource"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._resource = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const EmbeddedResource &data)
{
    QJsonObject obj{{"resource", toJsonValue(data._resource)}};
    if (data._annotations.has_value())
        obj.insert("annotations", toJson(*data._annotations));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ImageContent> fromJson<ImageContent>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ImageContent");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("data"))
        return Utils::ResultError("Missing required field: data");
    if (!obj["data"].isString())
        return Utils::ResultError("Invalid type for field: data");
    if (!obj.contains("mimeType"))
        return Utils::ResultError("Missing required field: mimeType");
    if (!obj["mimeType"].isString())
        return Utils::ResultError("Invalid type for field: mimeType");
    ImageContent result;
    // "annotations": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("annotations") && !obj["annotations"].isNull()) {
            const auto annotationsRes0 = fromJson<Annotations>("annotations", obj["annotations"]);
            if (!annotationsRes0)
                return Utils::ResultError(annotationsRes0.error());
            result._annotations = *annotationsRes0;
        }
        return {};
    }();
    result._data = obj.value("data").toString();
    result._mimeType = obj.value("mimeType").toString();
    if (obj.contains("uri"))
        if (!obj["uri"].isNull()) {
            result._uri = obj.value("uri").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ImageContent &data)
{
    QJsonObject obj{
        {"data", data._data},
        {"mimeType", data._mimeType}
    };
    if (data._annotations.has_value())
        obj.insert("annotations", toJson(*data._annotations));
    if (data._uri.has_value())
        obj.insert("uri", *data._uri);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ResourceLink> fromJson<ResourceLink>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ResourceLink");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    if (!obj.contains("uri"))
        return Utils::ResultError("Missing required field: uri");
    if (!obj["uri"].isString())
        return Utils::ResultError("Invalid type for field: uri");
    ResourceLink result;
    // "annotations": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("annotations") && !obj["annotations"].isNull()) {
            const auto annotationsRes0 = fromJson<Annotations>("annotations", obj["annotations"]);
            if (!annotationsRes0)
                return Utils::ResultError(annotationsRes0.error());
            result._annotations = *annotationsRes0;
        }
        return {};
    }();
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("mimeType"))
        if (!obj["mimeType"].isNull()) {
            result._mimeType = obj.value("mimeType").toString();
        }
    result._name = obj.value("name").toString();
    if (obj.contains("size"))
        if (!obj["size"].isNull()) {
            result._size = obj.value("size").toInt();
        }
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    result._uri = obj.value("uri").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ResourceLink &data)
{
    QJsonObject obj{
        {"name", data._name},
        {"uri", data._uri}
    };
    if (data._annotations.has_value())
        obj.insert("annotations", toJson(*data._annotations));
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data._mimeType.has_value())
        obj.insert("mimeType", *data._mimeType);
    if (data._size.has_value())
        obj.insert("size", *data._size);
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<TextContent> fromJson<TextContent>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for TextContent");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("text"))
        return Utils::ResultError("Missing required field: text");
    if (!obj["text"].isString())
        return Utils::ResultError("Invalid type for field: text");
    TextContent result;
    // "annotations": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("annotations") && !obj["annotations"].isNull()) {
            const auto annotationsRes0 = fromJson<Annotations>("annotations", obj["annotations"]);
            if (!annotationsRes0)
                return Utils::ResultError(annotationsRes0.error());
            result._annotations = *annotationsRes0;
        }
        return {};
    }();
    result._text = obj.value("text").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const TextContent &data)
{
    QJsonObject obj{{"text", data._text}};
    if (data._annotations.has_value())
        obj.insert("annotations", toJson(*data._annotations));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ContentBlock> fromJson<ContentBlock>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid ContentBlock: expected object");
    const QString dispatchValue = val.toObject().value("type").toString();
    if (dispatchValue == "text") {
        const auto res0 = fromJson<TextContent>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        return ContentBlock(*res0);
    }
    else if (dispatchValue == "image") {
        const auto res1 = fromJson<ImageContent>(val);
        if (!res1)
            return Utils::ResultError(res1.error());
        return ContentBlock(*res1);
    }
    else if (dispatchValue == "audio") {
        const auto res2 = fromJson<AudioContent>(val);
        if (!res2)
            return Utils::ResultError(res2.error());
        return ContentBlock(*res2);
    }
    else if (dispatchValue == "resource_link") {
        const auto res3 = fromJson<ResourceLink>(val);
        if (!res3)
            return Utils::ResultError(res3.error());
        return ContentBlock(*res3);
    }
    else if (dispatchValue == "resource") {
        const auto res4 = fromJson<EmbeddedResource>(val);
        if (!res4)
            return Utils::ResultError(res4.error());
        return ContentBlock(*res4);
    }
    return Utils::ResultError("Invalid ContentBlock: unknown type \"" + dispatchValue + "\"");
}

QString dispatchValue(const ContentBlock &val)
{
    return std::visit([](const auto &v) -> QString {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, TextContent>) return "text";
        else if constexpr (std::is_same_v<T, ImageContent>) return "image";
        else if constexpr (std::is_same_v<T, AudioContent>) return "audio";
        else if constexpr (std::is_same_v<T, ResourceLink>) return "resource_link";
        else if constexpr (std::is_same_v<T, EmbeddedResource>) return "resource";
        return {};
    }, val);
}

QJsonObject toJson(const ContentBlock &val)
{
    QJsonObject obj = std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QJsonObject>) {
            return v;
        } else {
            return toJson(v);
        }
    }, val);
    obj.insert("type", dispatchValue(val));
    return obj;
}

QJsonValue toJsonValue(const ContentBlock &val)
{
    return toJson(val);
}

template<>
Utils::Result<Content> fromJson<Content>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for Content");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("content"))
        return Utils::ResultError("Missing required field: content");
    Content result;
    const auto res0 = fromJson<ContentBlock>("content", obj["content"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._content = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const Content &data)
{
    QJsonObject obj{{"content", toJsonValue(data._content)}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<Diff> fromJson<Diff>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for Diff");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("path"))
        return Utils::ResultError("Missing required field: path");
    if (!obj["path"].isString())
        return Utils::ResultError("Invalid type for field: path");
    if (!obj.contains("newText"))
        return Utils::ResultError("Missing required field: newText");
    if (!obj["newText"].isString())
        return Utils::ResultError("Invalid type for field: newText");
    Diff result;
    result._path = obj.value("path").toString();
    if (obj.contains("oldText"))
        if (!obj["oldText"].isNull()) {
            result._oldText = obj.value("oldText").toString();
        }
    result._newText = obj.value("newText").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const Diff &data)
{
    QJsonObject obj{
        {"path", data._path},
        {"newText", data._newText}
    };
    if (data._oldText.has_value())
        obj.insert("oldText", *data._oldText);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionReference> fromJson<SessionReference>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionReference");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    SessionReference result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionReference &data)
{
    QJsonObject obj{{"sessionId", data._sessionId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<Terminal> fromJson<Terminal>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for Terminal");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("terminalId"))
        return Utils::ResultError("Missing required field: terminalId");
    if (!obj["terminalId"].isString())
        return Utils::ResultError("Invalid type for field: terminalId");
    Terminal result;
    const auto res0 = fromJson<TerminalId>("terminalId", obj["terminalId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._terminalId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const Terminal &data)
{
    QJsonObject obj{{"terminalId", data._terminalId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ToolCallContent> fromJson<ToolCallContent>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid ToolCallContent: expected object");
    const QString dispatchValue = val.toObject().value("type").toString();
    if (dispatchValue == "content") {
        const auto res0 = fromJson<Content>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        return ToolCallContent(*res0);
    }
    else if (dispatchValue == "diff") {
        const auto res1 = fromJson<Diff>(val);
        if (!res1)
            return Utils::ResultError(res1.error());
        return ToolCallContent(*res1);
    }
    else if (dispatchValue == "terminal") {
        const auto res2 = fromJson<Terminal>(val);
        if (!res2)
            return Utils::ResultError(res2.error());
        return ToolCallContent(*res2);
    }
    else if (dispatchValue == "session") {
        const auto res3 = fromJson<SessionReference>(val);
        if (!res3)
            return Utils::ResultError(res3.error());
        return ToolCallContent(*res3);
    }
    return Utils::ResultError("Invalid ToolCallContent: unknown type \"" + dispatchValue + "\"");
}

QString dispatchValue(const ToolCallContent &val)
{
    return std::visit([](const auto &v) -> QString {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, Content>) return "content";
        else if constexpr (std::is_same_v<T, Diff>) return "diff";
        else if constexpr (std::is_same_v<T, Terminal>) return "terminal";
        else if constexpr (std::is_same_v<T, SessionReference>) return "session";
        return {};
    }, val);
}

QJsonObject toJson(const ToolCallContent &val)
{
    QJsonObject obj = std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QJsonObject>) {
            return v;
        } else {
            return toJson(v);
        }
    }, val);
    obj.insert("type", dispatchValue(val));
    return obj;
}

QJsonValue toJsonValue(const ToolCallContent &val)
{
    return toJson(val);
}

template<>
Utils::Result<ToolCallLocation> fromJson<ToolCallLocation>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ToolCallLocation");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("path"))
        return Utils::ResultError("Missing required field: path");
    if (!obj["path"].isString())
        return Utils::ResultError("Invalid type for field: path");
    ToolCallLocation result;
    result._path = obj.value("path").toString();
    if (obj.contains("line"))
        if (!obj["line"].isNull()) {
            result._line = obj.value("line").toInt();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ToolCallLocation &data)
{
    QJsonObject obj{{"path", data._path}};
    if (data._line.has_value())
        obj.insert("line", *data._line);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

QString toString(ToolCallStatus v)
{
    switch(v) {
        case ToolCallStatus::pending: return "pending";
        case ToolCallStatus::in_progress: return "in_progress";
        case ToolCallStatus::completed: return "completed";
        case ToolCallStatus::failed: return "failed";
    }
    return {};
}

template<>
Utils::Result<ToolCallStatus> fromJson<ToolCallStatus>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for ToolCallStatus");
    const QString str = val.toString();
    if (str == "pending") return ToolCallStatus::pending;
    if (str == "in_progress") return ToolCallStatus::in_progress;
    if (str == "completed") return ToolCallStatus::completed;
    if (str == "failed") return ToolCallStatus::failed;
    return Utils::ResultError("Invalid ToolCallStatus value: " + str);
}

QJsonValue toJsonValue(const ToolCallStatus &v)
{
    return toString(v);
}

QString toString(ToolKind v)
{
    switch(v) {
        case ToolKind::read: return "read";
        case ToolKind::edit: return "edit";
        case ToolKind::delete_: return "delete";
        case ToolKind::move: return "move";
        case ToolKind::search: return "search";
        case ToolKind::execute: return "execute";
        case ToolKind::think: return "think";
        case ToolKind::fetch: return "fetch";
        case ToolKind::switch_mode: return "switch_mode";
        case ToolKind::other: return "other";
    }
    return {};
}

template<>
Utils::Result<ToolKind> fromJson<ToolKind>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for ToolKind");
    const QString str = val.toString();
    if (str == "read") return ToolKind::read;
    if (str == "edit") return ToolKind::edit;
    if (str == "delete") return ToolKind::delete_;
    if (str == "move") return ToolKind::move;
    if (str == "search") return ToolKind::search;
    if (str == "execute") return ToolKind::execute;
    if (str == "think") return ToolKind::think;
    if (str == "fetch") return ToolKind::fetch;
    if (str == "switch_mode") return ToolKind::switch_mode;
    if (str == "other") return ToolKind::other;
    return Utils::ResultError("Invalid ToolKind value: " + str);
}

QJsonValue toJsonValue(const ToolKind &v)
{
    return toString(v);
}

template<>
Utils::Result<ToolCallUpdate> fromJson<ToolCallUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ToolCallUpdate");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("toolCallId"))
        return Utils::ResultError("Missing required field: toolCallId");
    if (!obj["toolCallId"].isString())
        return Utils::ResultError("Invalid type for field: toolCallId");
    ToolCallUpdate result;
    const auto res0 = fromJson<ToolCallId>("toolCallId", obj["toolCallId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._toolCallId = *res0;
    // "kind": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("kind") && !obj["kind"].isNull()) {
            const auto kindRes0 = fromJson<ToolKind>("kind", obj["kind"]);
            if (!kindRes0)
                return Utils::ResultError(kindRes0.error());
            result._kind = *kindRes0;
        }
        return {};
    }();
    // "status": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("status") && !obj["status"].isNull()) {
            const auto statusRes0 = fromJson<ToolCallStatus>("status", obj["status"]);
            if (!statusRes0)
                return Utils::ResultError(statusRes0.error());
            result._status = *statusRes0;
        }
        return {};
    }();
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    if (obj.contains("name"))
        if (!obj["name"].isNull()) {
            result._name = obj.value("name").toString();
        }
    if (obj.contains("content"))
        if (!obj["content"].isNull()) {
            result._content = obj.value("content").toArray();
        }
    if (obj.contains("locations"))
        if (!obj["locations"].isNull()) {
            result._locations = obj.value("locations").toArray();
        }
    if (obj.contains("rawInput"))
        result._rawInput = obj.value("rawInput");
    if (obj.contains("rawOutput"))
        result._rawOutput = obj.value("rawOutput");
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ToolCallUpdate &data)
{
    QJsonObject obj{{"toolCallId", data._toolCallId}};
    if (data._kind.has_value())
        obj.insert("kind", toJsonValue(*data._kind));
    if (data._status.has_value())
        obj.insert("status", toJsonValue(*data._status));
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data._name.has_value())
        obj.insert("name", *data._name);
    if (data._content.has_value())
        obj.insert("content", *data._content);
    if (data._locations.has_value())
        obj.insert("locations", *data._locations);
    if (data._rawInput.has_value())
        obj.insert("rawInput", *data._rawInput);
    if (data._rawOutput.has_value())
        obj.insert("rawOutput", *data._rawOutput);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<RequestPermissionRequest> fromJson<RequestPermissionRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for RequestPermissionRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("toolCall"))
        return Utils::ResultError("Missing required field: toolCall");
    if (!obj["toolCall"].isObject())
        return Utils::ResultError("Invalid type for field: toolCall");
    if (!obj.contains("options"))
        return Utils::ResultError("Missing required field: options");
    if (!obj["options"].isArray())
        return Utils::ResultError("Invalid type for field: options");
    RequestPermissionRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    const auto res1 = fromJson<ToolCallUpdate>("toolCall", obj["toolCall"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._toolCall = *res1;
    {
        const QJsonArray arr = obj["options"].toArray();
        for (const QJsonValue &v : arr) {
            const auto res2 = fromJson<PermissionOption>("options", v);
            if (!res2)
                return Utils::ResultError(res2.error());
            result._options.append(*res2);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const RequestPermissionRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"toolCall", toJson(data._toolCall)}
    };
    QJsonArray arr_options;
    for (const auto &v : data._options) arr_options.append(toJson(v));
    obj.insert("options", arr_options);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<TerminalOutputRequest> fromJson<TerminalOutputRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for TerminalOutputRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("terminalId"))
        return Utils::ResultError("Missing required field: terminalId");
    if (!obj["terminalId"].isString())
        return Utils::ResultError("Invalid type for field: terminalId");
    TerminalOutputRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    const auto res1 = fromJson<TerminalId>("terminalId", obj["terminalId"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._terminalId = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const TerminalOutputRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"terminalId", data._terminalId}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<WaitForTerminalExitRequest> fromJson<WaitForTerminalExitRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for WaitForTerminalExitRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("terminalId"))
        return Utils::ResultError("Missing required field: terminalId");
    if (!obj["terminalId"].isString())
        return Utils::ResultError("Invalid type for field: terminalId");
    WaitForTerminalExitRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    const auto res1 = fromJson<TerminalId>("terminalId", obj["terminalId"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._terminalId = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const WaitForTerminalExitRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"terminalId", data._terminalId}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<WriteTextFileRequest> fromJson<WriteTextFileRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for WriteTextFileRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("path"))
        return Utils::ResultError("Missing required field: path");
    if (!obj["path"].isString())
        return Utils::ResultError("Invalid type for field: path");
    if (!obj.contains("content"))
        return Utils::ResultError("Missing required field: content");
    if (!obj["content"].isString())
        return Utils::ResultError("Invalid type for field: content");
    WriteTextFileRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    result._path = obj.value("path").toString();
    result._content = obj.value("content").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const WriteTextFileRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"path", data._path},
        {"content", data._content}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AgentRequest> fromJson<AgentRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AgentRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("id"))
        return Utils::ResultError("Missing required field: id");
    if (!obj.contains("method"))
        return Utils::ResultError("Missing required field: method");
    if (!obj["method"].isString())
        return Utils::ResultError("Invalid type for field: method");
    AgentRequest result;
    const auto res0 = fromJson<RequestId>("id", obj["id"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._id = *res0;
    result._method = obj.value("method").toString();
    if (obj.contains("params"))
        result._params = obj.value("params").toString();
    return result;
}

QJsonObject toJson(const AgentRequest &data)
{
    QJsonObject obj{
        {"id", toJsonValue(data._id)},
        {"method", data._method}
    };
    if (data._params.has_value())
        obj.insert("params", *data._params);
    return obj;
}

template<>
Utils::Result<AuthenticateResponse> fromJson<AuthenticateResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AuthenticateResponse");
    const QJsonObject obj = val.toObject();
    AuthenticateResponse result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const AuthenticateResponse &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<CloseSessionResponse> fromJson<CloseSessionResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CloseSessionResponse");
    const QJsonObject obj = val.toObject();
    CloseSessionResponse result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const CloseSessionResponse &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<DeleteSessionResponse> fromJson<DeleteSessionResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for DeleteSessionResponse");
    const QJsonObject obj = val.toObject();
    DeleteSessionResponse result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const DeleteSessionResponse &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<Error> fromJson<Error>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for Error");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("code"))
        return Utils::ResultError("Missing required field: code");
    if (!obj["code"].isDouble())
        return Utils::ResultError("Invalid type for field: code");
    if (!obj.contains("message"))
        return Utils::ResultError("Missing required field: message");
    if (!obj["message"].isString())
        return Utils::ResultError("Invalid type for field: message");
    Error result;
    result._code = obj.value("code").toInt();
    result._message = obj.value("message").toString();
    if (obj.contains("data"))
        result._data = obj.value("data");
    return result;
}

QJsonObject toJson(const Error &data)
{
    QJsonObject obj{
        {"code", data._code},
        {"message", data._message}
    };
    if (data._data.has_value())
        obj.insert("data", *data._data);
    return obj;
}

template<>
Utils::Result<LogoutCapabilities> fromJson<LogoutCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for LogoutCapabilities");
    const QJsonObject obj = val.toObject();
    LogoutCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const LogoutCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AgentAuthCapabilities> fromJson<AgentAuthCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AgentAuthCapabilities");
    const QJsonObject obj = val.toObject();
    AgentAuthCapabilities result;
    // "logout": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("logout") && !obj["logout"].isNull()) {
            const auto logoutRes0 = fromJson<LogoutCapabilities>("logout", obj["logout"]);
            if (!logoutRes0)
                return Utils::ResultError(logoutRes0.error());
            result._logout = *logoutRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const AgentAuthCapabilities &data)
{
    QJsonObject obj;
    if (data._logout.has_value())
        obj.insert("logout", toJson(*data._logout));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<McpCapabilities> fromJson<McpCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for McpCapabilities");
    const QJsonObject obj = val.toObject();
    McpCapabilities result;
    if (obj.contains("http"))
        result._http = obj.value("http").toBool();
    if (obj.contains("sse"))
        result._sse = obj.value("sse").toBool();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const McpCapabilities &data)
{
    QJsonObject obj;
    if (data._http.has_value())
        obj.insert("http", *data._http);
    if (data._sse.has_value())
        obj.insert("sse", *data._sse);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<PromptCapabilities> fromJson<PromptCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for PromptCapabilities");
    const QJsonObject obj = val.toObject();
    PromptCapabilities result;
    if (obj.contains("image"))
        result._image = obj.value("image").toBool();
    if (obj.contains("audio"))
        result._audio = obj.value("audio").toBool();
    if (obj.contains("embeddedContext"))
        result._embeddedContext = obj.value("embeddedContext").toBool();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const PromptCapabilities &data)
{
    QJsonObject obj;
    if (data._image.has_value())
        obj.insert("image", *data._image);
    if (data._audio.has_value())
        obj.insert("audio", *data._audio);
    if (data._embeddedContext.has_value())
        obj.insert("embeddedContext", *data._embeddedContext);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionAdditionalDirectoriesCapabilities> fromJson<SessionAdditionalDirectoriesCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionAdditionalDirectoriesCapabilities");
    const QJsonObject obj = val.toObject();
    SessionAdditionalDirectoriesCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionAdditionalDirectoriesCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionCloseCapabilities> fromJson<SessionCloseCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionCloseCapabilities");
    const QJsonObject obj = val.toObject();
    SessionCloseCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionCloseCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionDeleteCapabilities> fromJson<SessionDeleteCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionDeleteCapabilities");
    const QJsonObject obj = val.toObject();
    SessionDeleteCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionDeleteCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionListCapabilities> fromJson<SessionListCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionListCapabilities");
    const QJsonObject obj = val.toObject();
    SessionListCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionListCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionResumeCapabilities> fromJson<SessionResumeCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionResumeCapabilities");
    const QJsonObject obj = val.toObject();
    SessionResumeCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionResumeCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionSystemPromptOverrideCapabilities> fromJson<SessionSystemPromptOverrideCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionSystemPromptOverrideCapabilities");
    const QJsonObject obj = val.toObject();
    SessionSystemPromptOverrideCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionSystemPromptOverrideCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionSystemPromptModeCapabilities> fromJson<SessionSystemPromptModeCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionSystemPromptModeCapabilities");
    const QJsonObject obj = val.toObject();
    SessionSystemPromptModeCapabilities result;
    // "override": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("override") && !obj["override"].isNull()) {
            const auto override_Res0 = fromJson<SessionSystemPromptOverrideCapabilities>("override", obj["override"]);
            if (!override_Res0)
                return Utils::ResultError(override_Res0.error());
            result._override_ = *override_Res0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionSystemPromptModeCapabilities &data)
{
    QJsonObject obj;
    if (data._override_.has_value())
        obj.insert("override", toJson(*data._override_));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionSystemPromptCapabilities> fromJson<SessionSystemPromptCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionSystemPromptCapabilities");
    const QJsonObject obj = val.toObject();
    SessionSystemPromptCapabilities result;
    // "mode": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("mode") && !obj["mode"].isNull()) {
            const auto modeRes0 = fromJson<SessionSystemPromptModeCapabilities>("mode", obj["mode"]);
            if (!modeRes0)
                return Utils::ResultError(modeRes0.error());
            result._mode = *modeRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionSystemPromptCapabilities &data)
{
    QJsonObject obj;
    if (data._mode.has_value())
        obj.insert("mode", toJson(*data._mode));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionCapabilities> fromJson<SessionCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionCapabilities");
    const QJsonObject obj = val.toObject();
    SessionCapabilities result;
    // "list": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("list") && !obj["list"].isNull()) {
            const auto listRes0 = fromJson<SessionListCapabilities>("list", obj["list"]);
            if (!listRes0)
                return Utils::ResultError(listRes0.error());
            result._list = *listRes0;
        }
        return {};
    }();
    // "delete": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("delete") && !obj["delete"].isNull()) {
            const auto delete_Res0 = fromJson<SessionDeleteCapabilities>("delete", obj["delete"]);
            if (!delete_Res0)
                return Utils::ResultError(delete_Res0.error());
            result._delete_ = *delete_Res0;
        }
        return {};
    }();
    // "additionalDirectories": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("additionalDirectories") && !obj["additionalDirectories"].isNull()) {
            const auto additionalDirectoriesRes0 = fromJson<SessionAdditionalDirectoriesCapabilities>("additionalDirectories", obj["additionalDirectories"]);
            if (!additionalDirectoriesRes0)
                return Utils::ResultError(additionalDirectoriesRes0.error());
            result._additionalDirectories = *additionalDirectoriesRes0;
        }
        return {};
    }();
    // "systemPrompt": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("systemPrompt") && !obj["systemPrompt"].isNull()) {
            const auto systemPromptRes0 = fromJson<SessionSystemPromptCapabilities>("systemPrompt", obj["systemPrompt"]);
            if (!systemPromptRes0)
                return Utils::ResultError(systemPromptRes0.error());
            result._systemPrompt = *systemPromptRes0;
        }
        return {};
    }();
    // "resume": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("resume") && !obj["resume"].isNull()) {
            const auto resumeRes0 = fromJson<SessionResumeCapabilities>("resume", obj["resume"]);
            if (!resumeRes0)
                return Utils::ResultError(resumeRes0.error());
            result._resume = *resumeRes0;
        }
        return {};
    }();
    // "close": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("close") && !obj["close"].isNull()) {
            const auto closeRes0 = fromJson<SessionCloseCapabilities>("close", obj["close"]);
            if (!closeRes0)
                return Utils::ResultError(closeRes0.error());
            result._close = *closeRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionCapabilities &data)
{
    QJsonObject obj;
    if (data._list.has_value())
        obj.insert("list", toJson(*data._list));
    if (data._delete_.has_value())
        obj.insert("delete", toJson(*data._delete_));
    if (data._additionalDirectories.has_value())
        obj.insert("additionalDirectories", toJson(*data._additionalDirectories));
    if (data._systemPrompt.has_value())
        obj.insert("systemPrompt", toJson(*data._systemPrompt));
    if (data._resume.has_value())
        obj.insert("resume", toJson(*data._resume));
    if (data._close.has_value())
        obj.insert("close", toJson(*data._close));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AgentCapabilities> fromJson<AgentCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AgentCapabilities");
    const QJsonObject obj = val.toObject();
    AgentCapabilities result;
    if (obj.contains("loadSession"))
        result._loadSession = obj.value("loadSession").toBool();
    // "promptCapabilities": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("promptCapabilities") && obj["promptCapabilities"].isObject()) {
            const auto promptCapabilitiesRes0 = fromJson<PromptCapabilities>("promptCapabilities", obj["promptCapabilities"]);
            if (!promptCapabilitiesRes0)
                return Utils::ResultError(promptCapabilitiesRes0.error());
            result._promptCapabilities = *promptCapabilitiesRes0;
        }
        return {};
    }();
    // "mcpCapabilities": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("mcpCapabilities") && obj["mcpCapabilities"].isObject()) {
            const auto mcpCapabilitiesRes0 = fromJson<McpCapabilities>("mcpCapabilities", obj["mcpCapabilities"]);
            if (!mcpCapabilitiesRes0)
                return Utils::ResultError(mcpCapabilitiesRes0.error());
            result._mcpCapabilities = *mcpCapabilitiesRes0;
        }
        return {};
    }();
    // "sessionCapabilities": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("sessionCapabilities") && obj["sessionCapabilities"].isObject()) {
            const auto sessionCapabilitiesRes0 = fromJson<SessionCapabilities>("sessionCapabilities", obj["sessionCapabilities"]);
            if (!sessionCapabilitiesRes0)
                return Utils::ResultError(sessionCapabilitiesRes0.error());
            result._sessionCapabilities = *sessionCapabilitiesRes0;
        }
        return {};
    }();
    // "auth": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("auth") && obj["auth"].isObject()) {
            const auto authRes0 = fromJson<AgentAuthCapabilities>("auth", obj["auth"]);
            if (!authRes0)
                return Utils::ResultError(authRes0.error());
            result._auth = *authRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const AgentCapabilities &data)
{
    QJsonObject obj;
    if (data._loadSession.has_value())
        obj.insert("loadSession", *data._loadSession);
    if (data._promptCapabilities.has_value())
        obj.insert("promptCapabilities", toJson(*data._promptCapabilities));
    if (data._mcpCapabilities.has_value())
        obj.insert("mcpCapabilities", toJson(*data._mcpCapabilities));
    if (data._sessionCapabilities.has_value())
        obj.insert("sessionCapabilities", toJson(*data._sessionCapabilities));
    if (data._auth.has_value())
        obj.insert("auth", toJson(*data._auth));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AuthMethodAgent> fromJson<AuthMethodAgent>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AuthMethodAgent");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("id"))
        return Utils::ResultError("Missing required field: id");
    if (!obj["id"].isString())
        return Utils::ResultError("Invalid type for field: id");
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    AuthMethodAgent result;
    const auto res0 = fromJson<AuthMethodId>("id", obj["id"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._id = *res0;
    result._name = obj.value("name").toString();
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const AuthMethodAgent &data)
{
    QJsonObject obj{
        {"id", data._id},
        {"name", data._name}
    };
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AuthMethodTerminal> fromJson<AuthMethodTerminal>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AuthMethodTerminal");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("id"))
        return Utils::ResultError("Missing required field: id");
    if (!obj["id"].isString())
        return Utils::ResultError("Invalid type for field: id");
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    AuthMethodTerminal result;
    const auto res0 = fromJson<AuthMethodId>("id", obj["id"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._id = *res0;
    result._name = obj.value("name").toString();
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("args") && obj["args"].isArray()) {
        const QJsonArray arr = obj["args"].toArray();
        QStringList list_args;
        for (const QJsonValue &v : arr) {
            list_args.append(v.toString());
        }
        result._args = list_args;
    }
    if (obj.contains("env") && obj["env"].isObject()) {
        const QJsonObject mapObj_env = obj["env"].toObject();
        QMap<QString, QString> map_env;
        for (auto it = mapObj_env.constBegin(); it != mapObj_env.constEnd(); ++it)
            map_env.insert(it.key(), it.value().toString());
        result._env = map_env;
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const AuthMethodTerminal &data)
{
    QJsonObject obj{
        {"id", data._id},
        {"name", data._name}
    };
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data._args.has_value()) {
        QJsonArray arr_args;
        for (const auto &v : *data._args) arr_args.append(v);
        obj.insert("args", arr_args);
    }
    if (data._env.has_value()) {
        QJsonObject map_env;
        for (auto it = data._env->constBegin(); it != data._env->constEnd(); ++it)
            map_env.insert(it.key(), QJsonValue(it.value()));
        obj.insert("env", map_env);
    }
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AuthMethod> fromJson<AuthMethod>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid AuthMethod: expected object");
    const QString dispatchValue = val.toObject().value("type").toString();
    if (dispatchValue == "terminal") {
        const auto res0 = fromJson<AuthMethodTerminal>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        return AuthMethod(*res0);
    }
    else if (dispatchValue == "agent") {
        const auto res1 = fromJson<AuthMethodAgent>(val);
        if (!res1)
            return Utils::ResultError(res1.error());
        return AuthMethod(*res1);
    }
    if (dispatchValue.isEmpty()) {
        const auto res2 = fromJson<AuthMethodAgent>(val);
        if (!res2)
            return Utils::ResultError(res2.error());
        return AuthMethod(*res2);
    }
    return Utils::ResultError("Invalid AuthMethod: unknown type \"" + dispatchValue + "\"");
}

QString dispatchValue(const AuthMethod &val)
{
    return std::visit([](const auto &v) -> QString {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, AuthMethodTerminal>) return "terminal";
        else if constexpr (std::is_same_v<T, AuthMethodAgent>) return "agent";
        return {};
    }, val);
}

QJsonObject toJson(const AuthMethod &val)
{
    QJsonObject obj = std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QJsonObject>) {
            return v;
        } else {
            return toJson(v);
        }
    }, val);
    obj.insert("type", dispatchValue(val));
    return obj;
}

QJsonValue toJsonValue(const AuthMethod &val)
{
    return toJson(val);
}

QString name(const AuthMethod &val)
{
    return std::visit([](const auto &v) -> QString { return v._name; }, val);
}

template<>
Utils::Result<Implementation> fromJson<Implementation>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for Implementation");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    if (!obj.contains("version"))
        return Utils::ResultError("Missing required field: version");
    if (!obj["version"].isString())
        return Utils::ResultError("Invalid type for field: version");
    Implementation result;
    result._name = obj.value("name").toString();
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    result._version = obj.value("version").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const Implementation &data)
{
    QJsonObject obj{
        {"name", data._name},
        {"version", data._version}
    };
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<> Utils::Result<ProtocolVersion> fromJson<ProtocolVersion>(const QJsonValue &val)
{
    if (!val.isDouble()) return Utils::ResultError("Expected number");
    return static_cast<int>(val.toDouble());
}

template<>
Utils::Result<InitializeResponse> fromJson<InitializeResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for InitializeResponse");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("protocolVersion"))
        return Utils::ResultError("Missing required field: protocolVersion");
    if (!obj["protocolVersion"].isDouble())
        return Utils::ResultError("Invalid type for field: protocolVersion");
    InitializeResponse result;
    const auto res0 = fromJson<ProtocolVersion>("protocolVersion", obj["protocolVersion"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._protocolVersion = *res0;
    // "agentCapabilities": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("agentCapabilities") && obj["agentCapabilities"].isObject()) {
            const auto agentCapabilitiesRes0 = fromJson<AgentCapabilities>("agentCapabilities", obj["agentCapabilities"]);
            if (!agentCapabilitiesRes0)
                return Utils::ResultError(agentCapabilitiesRes0.error());
            result._agentCapabilities = *agentCapabilitiesRes0;
        }
        return {};
    }();
    if (obj.contains("authMethods") && obj["authMethods"].isArray()) {
        const QJsonArray arr = obj["authMethods"].toArray();
        QList<AuthMethod> list_authMethods;
        for (const QJsonValue &v : arr) {
            const auto authMethodsItem = fromJson<AuthMethod>("authMethods", v);
            if (!authMethodsItem)
                continue;
            list_authMethods.append(*authMethodsItem);
        }
        result._authMethods = list_authMethods;
    }
    // "agentInfo": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("agentInfo") && !obj["agentInfo"].isNull()) {
            const auto agentInfoRes0 = fromJson<Implementation>("agentInfo", obj["agentInfo"]);
            if (!agentInfoRes0)
                return Utils::ResultError(agentInfoRes0.error());
            result._agentInfo = *agentInfoRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const InitializeResponse &data)
{
    QJsonObject obj{{"protocolVersion", data._protocolVersion}};
    if (data._agentCapabilities.has_value())
        obj.insert("agentCapabilities", toJson(*data._agentCapabilities));
    if (data._authMethods.has_value()) {
        QJsonArray arr_authMethods;
        for (const auto &v : *data._authMethods) arr_authMethods.append(toJsonValue(v));
        obj.insert("authMethods", arr_authMethods);
    }
    if (data._agentInfo.has_value())
        obj.insert("agentInfo", toJson(*data._agentInfo));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionInfo> fromJson<SessionInfo>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionInfo");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("cwd"))
        return Utils::ResultError("Missing required field: cwd");
    if (!obj["cwd"].isString())
        return Utils::ResultError("Invalid type for field: cwd");
    SessionInfo result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    result._cwd = obj.value("cwd").toString();
    if (obj.contains("additionalDirectories") && obj["additionalDirectories"].isArray()) {
        const QJsonArray arr = obj["additionalDirectories"].toArray();
        QStringList list_additionalDirectories;
        for (const QJsonValue &v : arr) {
            list_additionalDirectories.append(v.toString());
        }
        result._additionalDirectories = list_additionalDirectories;
    }
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    if (obj.contains("updatedAt"))
        if (!obj["updatedAt"].isNull()) {
            result._updatedAt = obj.value("updatedAt").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionInfo &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"cwd", data._cwd}
    };
    if (data._additionalDirectories.has_value()) {
        QJsonArray arr_additionalDirectories;
        for (const auto &v : *data._additionalDirectories) arr_additionalDirectories.append(v);
        obj.insert("additionalDirectories", arr_additionalDirectories);
    }
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data._updatedAt.has_value())
        obj.insert("updatedAt", *data._updatedAt);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ListSessionsResponse> fromJson<ListSessionsResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ListSessionsResponse");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessions"))
        return Utils::ResultError("Missing required field: sessions");
    if (!obj["sessions"].isArray())
        return Utils::ResultError("Invalid type for field: sessions");
    ListSessionsResponse result;
    {
        const QJsonArray arr = obj["sessions"].toArray();
        for (const QJsonValue &v : arr) {
            const auto sessionsItem = fromJson<SessionInfo>("sessions", v);
            if (!sessionsItem)
                continue;
            result._sessions.append(*sessionsItem);
        }
    }
    if (obj.contains("nextCursor"))
        if (!obj["nextCursor"].isNull()) {
            result._nextCursor = obj.value("nextCursor").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ListSessionsResponse &data)
{
    QJsonObject obj;
    QJsonArray arr_sessions;
    for (const auto &v : data._sessions) arr_sessions.append(toJson(v));
    obj.insert("sessions", arr_sessions);
    if (data._nextCursor.has_value())
        obj.insert("nextCursor", *data._nextCursor);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionConfigBoolean> fromJson<SessionConfigBoolean>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionConfigBoolean");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("currentValue"))
        return Utils::ResultError("Missing required field: currentValue");
    if (!obj["currentValue"].isBool())
        return Utils::ResultError("Invalid type for field: currentValue");
    SessionConfigBoolean result;
    result._currentValue = obj.value("currentValue").toBool();
    return result;
}

QJsonObject toJson(const SessionConfigBoolean &data)
{
    QJsonObject obj{{"currentValue", data._currentValue}};
    return obj;
}

QString toString(SessionConfigOptionCategory v)
{
    switch(v) {
        case SessionConfigOptionCategory::mode: return "mode";
        case SessionConfigOptionCategory::model: return "model";
        case SessionConfigOptionCategory::model_config: return "model_config";
        case SessionConfigOptionCategory::thought_level: return "thought_level";
    }
    return {};
}

template<>
Utils::Result<SessionConfigOptionCategory> fromJson<SessionConfigOptionCategory>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for SessionConfigOptionCategory");
    const QString str = val.toString();
    if (str == "mode") return SessionConfigOptionCategory::mode;
    if (str == "model") return SessionConfigOptionCategory::model;
    if (str == "model_config") return SessionConfigOptionCategory::model_config;
    if (str == "thought_level") return SessionConfigOptionCategory::thought_level;
    return Utils::ResultError("Invalid SessionConfigOptionCategory value: " + str);
}

QJsonValue toJsonValue(const SessionConfigOptionCategory &v)
{
    return toString(v);
}

template<>
Utils::Result<SessionConfigSelectOption> fromJson<SessionConfigSelectOption>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionConfigSelectOption");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("value"))
        return Utils::ResultError("Missing required field: value");
    if (!obj["value"].isString())
        return Utils::ResultError("Invalid type for field: value");
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    SessionConfigSelectOption result;
    const auto res0 = fromJson<SessionConfigValueId>("value", obj["value"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._value = *res0;
    result._name = obj.value("name").toString();
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionConfigSelectOption &data)
{
    QJsonObject obj{
        {"value", data._value},
        {"name", data._name}
    };
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionConfigSelectGroup> fromJson<SessionConfigSelectGroup>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionConfigSelectGroup");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("group"))
        return Utils::ResultError("Missing required field: group");
    if (!obj["group"].isString())
        return Utils::ResultError("Invalid type for field: group");
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    if (!obj.contains("options"))
        return Utils::ResultError("Missing required field: options");
    if (!obj["options"].isArray())
        return Utils::ResultError("Invalid type for field: options");
    SessionConfigSelectGroup result;
    const auto res0 = fromJson<SessionConfigGroupId>("group", obj["group"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._group = *res0;
    result._name = obj.value("name").toString();
    {
        const QJsonArray arr = obj["options"].toArray();
        for (const QJsonValue &v : arr) {
            const auto optionsItem = fromJson<SessionConfigSelectOption>("options", v);
            if (!optionsItem)
                continue;
            result._options.append(*optionsItem);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionConfigSelectGroup &data)
{
    QJsonObject obj{
        {"group", data._group},
        {"name", data._name}
    };
    QJsonArray arr_options;
    for (const auto &v : data._options) arr_options.append(toJson(v));
    obj.insert("options", arr_options);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionConfigSelectOptions> fromJson<SessionConfigSelectOptions>(const QJsonValue &val)
{
    if (val.isArray()) {
        bool ok = true;
        QList<SessionConfigSelectOption> list;
        for (const auto &elem : val.toArray()) {
            auto r = fromJson<SessionConfigSelectOption>(elem);
            if (!r) { ok = false; break; }
            list.append(*r);
        }
        if (ok) return SessionConfigSelectOptions(std::move(list));
    }
    if (val.isArray()) {
        bool ok = true;
        QList<SessionConfigSelectGroup> list;
        for (const auto &elem : val.toArray()) {
            auto r = fromJson<SessionConfigSelectGroup>(elem);
            if (!r) { ok = false; break; }
            list.append(*r);
        }
        if (ok) return SessionConfigSelectOptions(std::move(list));
    }
    return Utils::ResultError("Invalid SessionConfigSelectOptions");
}

QJsonValue toJsonValue(const SessionConfigSelectOptions &val)
{
    return std::visit([](const auto &v) -> QJsonValue {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QList<SessionConfigSelectOption>>) {
            QJsonArray arr;
            for (const auto &elem : v)
                arr.append(toJson(elem));
            return arr;
        } else
        if constexpr (std::is_same_v<T, QList<SessionConfigSelectGroup>>) {
            QJsonArray arr;
            for (const auto &elem : v)
                arr.append(toJson(elem));
            return arr;
        } else
        {
            return QVariant::fromValue(v).toJsonValue();
        }
    }, val);
}

template<>
Utils::Result<SessionConfigSelect> fromJson<SessionConfigSelect>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionConfigSelect");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("currentValue"))
        return Utils::ResultError("Missing required field: currentValue");
    if (!obj["currentValue"].isString())
        return Utils::ResultError("Invalid type for field: currentValue");
    if (!obj.contains("options"))
        return Utils::ResultError("Missing required field: options");
    SessionConfigSelect result;
    const auto res0 = fromJson<SessionConfigValueId>("currentValue", obj["currentValue"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._currentValue = *res0;
    const auto res1 = fromJson<SessionConfigSelectOptions>("options", obj["options"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._options = *res1;
    return result;
}

QJsonObject toJson(const SessionConfigSelect &data)
{
    QJsonObject obj{
        {"currentValue", data._currentValue},
        {"options", toJsonValue(data._options)}
    };
    return obj;
}

template<>
Utils::Result<SessionConfigOption> fromJson<SessionConfigOption>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionConfigOption");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("id"))
        return Utils::ResultError("Missing required field: id");
    if (!obj["id"].isString())
        return Utils::ResultError("Invalid type for field: id");
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    SessionConfigOption result;
    const auto res0 = fromJson<SessionConfigId>("id", obj["id"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._id = *res0;
    result._name = obj.value("name").toString();
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    // "category": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("category") && !obj["category"].isNull()) {
            const auto categoryRes0 = fromJson<SessionConfigOptionCategory>("category", obj["category"]);
            if (!categoryRes0)
                return Utils::ResultError(categoryRes0.error());
            result._category = *categoryRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    {
        const QSet<QString> knownKeys{"id", "name", "description", "category", "_meta"};
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!knownKeys.contains(it.key()))
                result._additionalProperties.insert(it.key(), it.value());
        }
    }
    return result;
}

QJsonObject toJson(const SessionConfigOption &data)
{
    QJsonObject obj{
        {"id", data._id},
        {"name", data._name}
    };
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data._category.has_value())
        obj.insert("category", toJsonValue(*data._category));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    for (auto it = data._additionalProperties.constBegin(); it != data._additionalProperties.constEnd(); ++it)
        obj.insert(it.key(), it.value());
    return obj;
}

template<>
Utils::Result<SessionMode> fromJson<SessionMode>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionMode");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("id"))
        return Utils::ResultError("Missing required field: id");
    if (!obj["id"].isString())
        return Utils::ResultError("Invalid type for field: id");
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    SessionMode result;
    const auto res0 = fromJson<SessionModeId>("id", obj["id"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._id = *res0;
    result._name = obj.value("name").toString();
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionMode &data)
{
    QJsonObject obj{
        {"id", data._id},
        {"name", data._name}
    };
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionModeState> fromJson<SessionModeState>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionModeState");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("currentModeId"))
        return Utils::ResultError("Missing required field: currentModeId");
    if (!obj["currentModeId"].isString())
        return Utils::ResultError("Invalid type for field: currentModeId");
    if (!obj.contains("availableModes"))
        return Utils::ResultError("Missing required field: availableModes");
    if (!obj["availableModes"].isArray())
        return Utils::ResultError("Invalid type for field: availableModes");
    SessionModeState result;
    const auto res0 = fromJson<SessionModeId>("currentModeId", obj["currentModeId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._currentModeId = *res0;
    {
        const QJsonArray arr = obj["availableModes"].toArray();
        for (const QJsonValue &v : arr) {
            const auto availableModesItem = fromJson<SessionMode>("availableModes", v);
            if (!availableModesItem)
                continue;
            result._availableModes.append(*availableModesItem);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionModeState &data)
{
    QJsonObject obj{{"currentModeId", data._currentModeId}};
    QJsonArray arr_availableModes;
    for (const auto &v : data._availableModes) arr_availableModes.append(toJson(v));
    obj.insert("availableModes", arr_availableModes);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<LoadSessionResponse> fromJson<LoadSessionResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for LoadSessionResponse");
    const QJsonObject obj = val.toObject();
    LoadSessionResponse result;
    // "modes": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("modes") && !obj["modes"].isNull()) {
            const auto modesRes0 = fromJson<SessionModeState>("modes", obj["modes"]);
            if (!modesRes0)
                return Utils::ResultError(modesRes0.error());
            result._modes = *modesRes0;
        }
        return {};
    }();
    if (obj.contains("configOptions"))
        if (!obj["configOptions"].isNull()) {
            result._configOptions = obj.value("configOptions").toArray();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const LoadSessionResponse &data)
{
    QJsonObject obj;
    if (data._modes.has_value())
        obj.insert("modes", toJson(*data._modes));
    if (data._configOptions.has_value())
        obj.insert("configOptions", *data._configOptions);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<LogoutResponse> fromJson<LogoutResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for LogoutResponse");
    const QJsonObject obj = val.toObject();
    LogoutResponse result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const LogoutResponse &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<NewSessionResponse> fromJson<NewSessionResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for NewSessionResponse");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    NewSessionResponse result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    // "modes": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("modes") && !obj["modes"].isNull()) {
            const auto modesRes0 = fromJson<SessionModeState>("modes", obj["modes"]);
            if (!modesRes0)
                return Utils::ResultError(modesRes0.error());
            result._modes = *modesRes0;
        }
        return {};
    }();
    if (obj.contains("configOptions"))
        if (!obj["configOptions"].isNull()) {
            result._configOptions = obj.value("configOptions").toArray();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const NewSessionResponse &data)
{
    QJsonObject obj{{"sessionId", data._sessionId}};
    if (data._modes.has_value())
        obj.insert("modes", toJson(*data._modes));
    if (data._configOptions.has_value())
        obj.insert("configOptions", *data._configOptions);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

QString toString(StopReason v)
{
    switch(v) {
        case StopReason::end_turn: return "end_turn";
        case StopReason::max_tokens: return "max_tokens";
        case StopReason::max_turn_requests: return "max_turn_requests";
        case StopReason::refusal: return "refusal";
        case StopReason::cancelled: return "cancelled";
    }
    return {};
}

template<>
Utils::Result<StopReason> fromJson<StopReason>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for StopReason");
    const QString str = val.toString();
    if (str == "end_turn") return StopReason::end_turn;
    if (str == "max_tokens") return StopReason::max_tokens;
    if (str == "max_turn_requests") return StopReason::max_turn_requests;
    if (str == "refusal") return StopReason::refusal;
    if (str == "cancelled") return StopReason::cancelled;
    return Utils::ResultError("Invalid StopReason value: " + str);
}

QJsonValue toJsonValue(const StopReason &v)
{
    return toString(v);
}

template<>
Utils::Result<PromptResponse> fromJson<PromptResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for PromptResponse");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("stopReason"))
        return Utils::ResultError("Missing required field: stopReason");
    PromptResponse result;
    const auto res0 = fromJson<StopReason>("stopReason", obj["stopReason"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._stopReason = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const PromptResponse &data)
{
    QJsonObject obj{{"stopReason", toJsonValue(data._stopReason)}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ResumeSessionResponse> fromJson<ResumeSessionResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ResumeSessionResponse");
    const QJsonObject obj = val.toObject();
    ResumeSessionResponse result;
    // "modes": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("modes") && !obj["modes"].isNull()) {
            const auto modesRes0 = fromJson<SessionModeState>("modes", obj["modes"]);
            if (!modesRes0)
                return Utils::ResultError(modesRes0.error());
            result._modes = *modesRes0;
        }
        return {};
    }();
    if (obj.contains("configOptions"))
        if (!obj["configOptions"].isNull()) {
            result._configOptions = obj.value("configOptions").toArray();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ResumeSessionResponse &data)
{
    QJsonObject obj;
    if (data._modes.has_value())
        obj.insert("modes", toJson(*data._modes));
    if (data._configOptions.has_value())
        obj.insert("configOptions", *data._configOptions);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SetSessionConfigOptionResponse> fromJson<SetSessionConfigOptionResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SetSessionConfigOptionResponse");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("configOptions"))
        return Utils::ResultError("Missing required field: configOptions");
    if (!obj["configOptions"].isArray())
        return Utils::ResultError("Invalid type for field: configOptions");
    SetSessionConfigOptionResponse result;
    {
        const QJsonArray arr = obj["configOptions"].toArray();
        for (const QJsonValue &v : arr) {
            const auto configOptionsItem = fromJson<SessionConfigOption>("configOptions", v);
            if (!configOptionsItem)
                continue;
            result._configOptions.append(*configOptionsItem);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SetSessionConfigOptionResponse &data)
{
    QJsonObject obj;
    QJsonArray arr_configOptions;
    for (const auto &v : data._configOptions) arr_configOptions.append(toJson(v));
    obj.insert("configOptions", arr_configOptions);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SetSessionModeResponse> fromJson<SetSessionModeResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SetSessionModeResponse");
    const QJsonObject obj = val.toObject();
    SetSessionModeResponse result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SetSessionModeResponse &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AgentResponse> fromJson<AgentResponse>(const QJsonValue &val)
{
    if (val.isObject())
        return AgentResponse(val.toObject());  // open union: preserve unknown variants raw
    return Utils::ResultError("Invalid AgentResponse");
}

QJsonValue toJsonValue(const AgentResponse &val)
{
    return std::visit([](const auto &v) -> QJsonValue {
        {
            return QVariant::fromValue(v).toJsonValue();
        }
    }, val);
}

template<>
Utils::Result<CompleteElicitationNotification> fromJson<CompleteElicitationNotification>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CompleteElicitationNotification");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("elicitationId"))
        return Utils::ResultError("Missing required field: elicitationId");
    if (!obj["elicitationId"].isString())
        return Utils::ResultError("Invalid type for field: elicitationId");
    CompleteElicitationNotification result;
    const auto res0 = fromJson<ElicitationId>("elicitationId", obj["elicitationId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._elicitationId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const CompleteElicitationNotification &data)
{
    QJsonObject obj{{"elicitationId", data._elicitationId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<UnstructuredCommandInput> fromJson<UnstructuredCommandInput>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for UnstructuredCommandInput");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("hint"))
        return Utils::ResultError("Missing required field: hint");
    if (!obj["hint"].isString())
        return Utils::ResultError("Invalid type for field: hint");
    UnstructuredCommandInput result;
    result._hint = obj.value("hint").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const UnstructuredCommandInput &data)
{
    QJsonObject obj{{"hint", data._hint}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AvailableCommandInput> fromJson<AvailableCommandInput>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid AvailableCommandInput: expected object");
    const QJsonObject obj = val.toObject();
    if (obj.contains("hint")) {
        const auto res0 = fromJson<UnstructuredCommandInput>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        return AvailableCommandInput(*res0);
    }
    return Utils::ResultError("Invalid AvailableCommandInput");
}

QString hint(const AvailableCommandInput &val)
{
    return std::visit([](const auto &v) -> QString { return v._hint; }, val);
}

QJsonObject toJson(const AvailableCommandInput &val)
{
    return std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QJsonObject>) {
            return v;
        } else {
            return toJson(v);
        }
    }, val);
}

QJsonValue toJsonValue(const AvailableCommandInput &val)
{
    return toJson(val);
}

template<>
Utils::Result<AvailableCommand> fromJson<AvailableCommand>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AvailableCommand");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    if (!obj.contains("description"))
        return Utils::ResultError("Missing required field: description");
    if (!obj["description"].isString())
        return Utils::ResultError("Invalid type for field: description");
    AvailableCommand result;
    result._name = obj.value("name").toString();
    result._description = obj.value("description").toString();
    // "input": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("input") && !obj["input"].isNull()) {
            const auto inputRes0 = fromJson<AvailableCommandInput>("input", obj["input"]);
            if (!inputRes0)
                return Utils::ResultError(inputRes0.error());
            result._input = *inputRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const AvailableCommand &data)
{
    QJsonObject obj{
        {"name", data._name},
        {"description", data._description}
    };
    if (data._input.has_value())
        obj.insert("input", toJsonValue(*data._input));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AvailableCommandsUpdate> fromJson<AvailableCommandsUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AvailableCommandsUpdate");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("availableCommands"))
        return Utils::ResultError("Missing required field: availableCommands");
    if (!obj["availableCommands"].isArray())
        return Utils::ResultError("Invalid type for field: availableCommands");
    AvailableCommandsUpdate result;
    {
        const QJsonArray arr = obj["availableCommands"].toArray();
        for (const QJsonValue &v : arr) {
            const auto availableCommandsItem = fromJson<AvailableCommand>("availableCommands", v);
            if (!availableCommandsItem)
                continue;
            result._availableCommands.append(*availableCommandsItem);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const AvailableCommandsUpdate &data)
{
    QJsonObject obj;
    QJsonArray arr_availableCommands;
    for (const auto &v : data._availableCommands) arr_availableCommands.append(toJson(v));
    obj.insert("availableCommands", arr_availableCommands);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<CompactionSummaryChunk> fromJson<CompactionSummaryChunk>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CompactionSummaryChunk");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("compactionId"))
        return Utils::ResultError("Missing required field: compactionId");
    if (!obj["compactionId"].isString())
        return Utils::ResultError("Invalid type for field: compactionId");
    if (!obj.contains("content"))
        return Utils::ResultError("Missing required field: content");
    CompactionSummaryChunk result;
    const auto res0 = fromJson<CompactionId>("compactionId", obj["compactionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._compactionId = *res0;
    const auto res1 = fromJson<ContentBlock>("content", obj["content"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._content = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const CompactionSummaryChunk &data)
{
    QJsonObject obj{
        {"compactionId", data._compactionId},
        {"content", toJsonValue(data._content)}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

QString toString(CompactionStatus v)
{
    switch(v) {
        case CompactionStatus::in_progress: return "in_progress";
        case CompactionStatus::completed: return "completed";
        case CompactionStatus::failed: return "failed";
        case CompactionStatus::cancelled: return "cancelled";
    }
    return {};
}

template<>
Utils::Result<CompactionStatus> fromJson<CompactionStatus>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for CompactionStatus");
    const QString str = val.toString();
    if (str == "in_progress") return CompactionStatus::in_progress;
    if (str == "completed") return CompactionStatus::completed;
    if (str == "failed") return CompactionStatus::failed;
    if (str == "cancelled") return CompactionStatus::cancelled;
    return Utils::ResultError("Invalid CompactionStatus value: " + str);
}

QJsonValue toJsonValue(const CompactionStatus &v)
{
    return toString(v);
}

template<>
Utils::Result<CompactionUpdate> fromJson<CompactionUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CompactionUpdate");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("compactionId"))
        return Utils::ResultError("Missing required field: compactionId");
    if (!obj["compactionId"].isString())
        return Utils::ResultError("Invalid type for field: compactionId");
    if (!obj.contains("status"))
        return Utils::ResultError("Missing required field: status");
    CompactionUpdate result;
    const auto res0 = fromJson<CompactionId>("compactionId", obj["compactionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._compactionId = *res0;
    const auto res1 = fromJson<CompactionStatus>("status", obj["status"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._status = *res1;
    if (obj.contains("summary"))
        if (!obj["summary"].isNull()) {
            result._summary = obj.value("summary").toArray();
        }
    if (obj.contains("error"))
        if (!obj["error"].isNull()) {
            result._error = obj.value("error").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const CompactionUpdate &data)
{
    QJsonObject obj{
        {"compactionId", data._compactionId},
        {"status", toJsonValue(data._status)}
    };
    if (data._summary.has_value())
        obj.insert("summary", *data._summary);
    if (data._error.has_value())
        obj.insert("error", *data._error);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ConfigOptionUpdate> fromJson<ConfigOptionUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ConfigOptionUpdate");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("configOptions"))
        return Utils::ResultError("Missing required field: configOptions");
    if (!obj["configOptions"].isArray())
        return Utils::ResultError("Invalid type for field: configOptions");
    ConfigOptionUpdate result;
    {
        const QJsonArray arr = obj["configOptions"].toArray();
        for (const QJsonValue &v : arr) {
            const auto configOptionsItem = fromJson<SessionConfigOption>("configOptions", v);
            if (!configOptionsItem)
                continue;
            result._configOptions.append(*configOptionsItem);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ConfigOptionUpdate &data)
{
    QJsonObject obj;
    QJsonArray arr_configOptions;
    for (const auto &v : data._configOptions) arr_configOptions.append(toJson(v));
    obj.insert("configOptions", arr_configOptions);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ContentChunk> fromJson<ContentChunk>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ContentChunk");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("content"))
        return Utils::ResultError("Missing required field: content");
    ContentChunk result;
    const auto res0 = fromJson<ContentBlock>("content", obj["content"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._content = *res0;
    // "messageId": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("messageId") && !obj["messageId"].isNull()) {
            const auto messageIdRes0 = fromJson<MessageId>("messageId", obj["messageId"]);
            if (!messageIdRes0)
                return Utils::ResultError(messageIdRes0.error());
            result._messageId = *messageIdRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ContentChunk &data)
{
    QJsonObject obj{{"content", toJsonValue(data._content)}};
    if (data._messageId.has_value())
        obj.insert("messageId", *data._messageId);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<CurrentModeUpdate> fromJson<CurrentModeUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CurrentModeUpdate");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("currentModeId"))
        return Utils::ResultError("Missing required field: currentModeId");
    if (!obj["currentModeId"].isString())
        return Utils::ResultError("Invalid type for field: currentModeId");
    CurrentModeUpdate result;
    const auto res0 = fromJson<SessionModeId>("currentModeId", obj["currentModeId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._currentModeId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const CurrentModeUpdate &data)
{
    QJsonObject obj{{"currentModeId", data._currentModeId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

QString toString(NoticeSeverity v)
{
    switch(v) {
        case NoticeSeverity::info: return "info";
        case NoticeSeverity::warning: return "warning";
        case NoticeSeverity::error: return "error";
    }
    return {};
}

template<>
Utils::Result<NoticeSeverity> fromJson<NoticeSeverity>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for NoticeSeverity");
    const QString str = val.toString();
    if (str == "info") return NoticeSeverity::info;
    if (str == "warning") return NoticeSeverity::warning;
    if (str == "error") return NoticeSeverity::error;
    return Utils::ResultError("Invalid NoticeSeverity value: " + str);
}

QJsonValue toJsonValue(const NoticeSeverity &v)
{
    return toString(v);
}

template<>
Utils::Result<Notice> fromJson<Notice>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for Notice");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("severity"))
        return Utils::ResultError("Missing required field: severity");
    if (!obj.contains("title"))
        return Utils::ResultError("Missing required field: title");
    if (!obj["title"].isString())
        return Utils::ResultError("Invalid type for field: title");
    Notice result;
    const auto res0 = fromJson<NoticeSeverity>("severity", obj["severity"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._severity = *res0;
    result._title = obj.value("title").toString();
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const Notice &data)
{
    QJsonObject obj{
        {"severity", toJsonValue(data._severity)},
        {"title", data._title}
    };
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

QString toString(PlanEntryPriority v)
{
    switch(v) {
        case PlanEntryPriority::high: return "high";
        case PlanEntryPriority::medium: return "medium";
        case PlanEntryPriority::low: return "low";
    }
    return {};
}

template<>
Utils::Result<PlanEntryPriority> fromJson<PlanEntryPriority>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for PlanEntryPriority");
    const QString str = val.toString();
    if (str == "high") return PlanEntryPriority::high;
    if (str == "medium") return PlanEntryPriority::medium;
    if (str == "low") return PlanEntryPriority::low;
    return Utils::ResultError("Invalid PlanEntryPriority value: " + str);
}

QJsonValue toJsonValue(const PlanEntryPriority &v)
{
    return toString(v);
}

QString toString(PlanEntryStatus v)
{
    switch(v) {
        case PlanEntryStatus::pending: return "pending";
        case PlanEntryStatus::in_progress: return "in_progress";
        case PlanEntryStatus::completed: return "completed";
    }
    return {};
}

template<>
Utils::Result<PlanEntryStatus> fromJson<PlanEntryStatus>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for PlanEntryStatus");
    const QString str = val.toString();
    if (str == "pending") return PlanEntryStatus::pending;
    if (str == "in_progress") return PlanEntryStatus::in_progress;
    if (str == "completed") return PlanEntryStatus::completed;
    return Utils::ResultError("Invalid PlanEntryStatus value: " + str);
}

QJsonValue toJsonValue(const PlanEntryStatus &v)
{
    return toString(v);
}

template<>
Utils::Result<PlanEntry> fromJson<PlanEntry>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for PlanEntry");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("content"))
        return Utils::ResultError("Missing required field: content");
    if (!obj["content"].isString())
        return Utils::ResultError("Invalid type for field: content");
    if (!obj.contains("priority"))
        return Utils::ResultError("Missing required field: priority");
    if (!obj.contains("status"))
        return Utils::ResultError("Missing required field: status");
    PlanEntry result;
    result._content = obj.value("content").toString();
    const auto res0 = fromJson<PlanEntryPriority>("priority", obj["priority"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._priority = *res0;
    const auto res1 = fromJson<PlanEntryStatus>("status", obj["status"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._status = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const PlanEntry &data)
{
    QJsonObject obj{
        {"content", data._content},
        {"priority", toJsonValue(data._priority)},
        {"status", toJsonValue(data._status)}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<Plan> fromJson<Plan>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for Plan");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("entries"))
        return Utils::ResultError("Missing required field: entries");
    if (!obj["entries"].isArray())
        return Utils::ResultError("Invalid type for field: entries");
    Plan result;
    {
        const QJsonArray arr = obj["entries"].toArray();
        for (const QJsonValue &v : arr) {
            const auto entriesItem = fromJson<PlanEntry>("entries", v);
            if (!entriesItem)
                continue;
            result._entries.append(*entriesItem);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const Plan &data)
{
    QJsonObject obj;
    QJsonArray arr_entries;
    for (const auto &v : data._entries) arr_entries.append(toJson(v));
    obj.insert("entries", arr_entries);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<PlanRemoved> fromJson<PlanRemoved>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for PlanRemoved");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("planId"))
        return Utils::ResultError("Missing required field: planId");
    if (!obj["planId"].isString())
        return Utils::ResultError("Invalid type for field: planId");
    PlanRemoved result;
    const auto res0 = fromJson<PlanId>("planId", obj["planId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._planId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const PlanRemoved &data)
{
    QJsonObject obj{{"planId", data._planId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<PlanItems> fromJson<PlanItems>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for PlanItems");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("planId"))
        return Utils::ResultError("Missing required field: planId");
    if (!obj["planId"].isString())
        return Utils::ResultError("Invalid type for field: planId");
    if (!obj.contains("entries"))
        return Utils::ResultError("Missing required field: entries");
    if (!obj["entries"].isArray())
        return Utils::ResultError("Invalid type for field: entries");
    PlanItems result;
    const auto res0 = fromJson<PlanId>("planId", obj["planId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._planId = *res0;
    {
        const QJsonArray arr = obj["entries"].toArray();
        for (const QJsonValue &v : arr) {
            const auto entriesItem = fromJson<PlanEntry>("entries", v);
            if (!entriesItem)
                continue;
            result._entries.append(*entriesItem);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const PlanItems &data)
{
    QJsonObject obj{{"planId", data._planId}};
    QJsonArray arr_entries;
    for (const auto &v : data._entries) arr_entries.append(toJson(v));
    obj.insert("entries", arr_entries);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<PlanMarkdown> fromJson<PlanMarkdown>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for PlanMarkdown");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("planId"))
        return Utils::ResultError("Missing required field: planId");
    if (!obj["planId"].isString())
        return Utils::ResultError("Invalid type for field: planId");
    if (!obj.contains("content"))
        return Utils::ResultError("Missing required field: content");
    if (!obj["content"].isString())
        return Utils::ResultError("Invalid type for field: content");
    PlanMarkdown result;
    const auto res0 = fromJson<PlanId>("planId", obj["planId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._planId = *res0;
    result._content = obj.value("content").toString();
    if (obj.contains("path"))
        if (!obj["path"].isNull()) {
            result._path = obj.value("path").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const PlanMarkdown &data)
{
    QJsonObject obj{
        {"planId", data._planId},
        {"content", data._content}
    };
    if (data._path.has_value())
        obj.insert("path", *data._path);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<PlanUpdateContent> fromJson<PlanUpdateContent>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid PlanUpdateContent: expected object");
    const QString dispatchValue = val.toObject().value("type").toString();
    if (dispatchValue == "items") {
        const auto res0 = fromJson<PlanItems>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        return PlanUpdateContent(*res0);
    }
    else if (dispatchValue == "markdown") {
        const auto res1 = fromJson<PlanMarkdown>(val);
        if (!res1)
            return Utils::ResultError(res1.error());
        return PlanUpdateContent(*res1);
    }
    return Utils::ResultError("Invalid PlanUpdateContent: unknown type \"" + dispatchValue + "\"");
}

QString dispatchValue(const PlanUpdateContent &val)
{
    return std::visit([](const auto &v) -> QString {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, PlanItems>) return "items";
        else if constexpr (std::is_same_v<T, PlanMarkdown>) return "markdown";
        return {};
    }, val);
}

QJsonObject toJson(const PlanUpdateContent &val)
{
    QJsonObject obj = std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QJsonObject>) {
            return v;
        } else {
            return toJson(v);
        }
    }, val);
    obj.insert("type", dispatchValue(val));
    return obj;
}

QJsonValue toJsonValue(const PlanUpdateContent &val)
{
    return toJson(val);
}

template<>
Utils::Result<PlanUpdate> fromJson<PlanUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for PlanUpdate");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("plan"))
        return Utils::ResultError("Missing required field: plan");
    PlanUpdate result;
    const auto res0 = fromJson<PlanUpdateContent>("plan", obj["plan"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._plan = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const PlanUpdate &data)
{
    QJsonObject obj{{"plan", toJsonValue(data._plan)}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionInfoUpdate> fromJson<SessionInfoUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionInfoUpdate");
    const QJsonObject obj = val.toObject();
    SessionInfoUpdate result;
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    if (obj.contains("updatedAt"))
        if (!obj["updatedAt"].isNull()) {
            result._updatedAt = obj.value("updatedAt").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionInfoUpdate &data)
{
    QJsonObject obj;
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data._updatedAt.has_value())
        obj.insert("updatedAt", *data._updatedAt);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionMessage> fromJson<SessionMessage>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionMessage");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("messageId"))
        return Utils::ResultError("Missing required field: messageId");
    if (!obj["messageId"].isString())
        return Utils::ResultError("Invalid type for field: messageId");
    SessionMessage result;
    const auto res0 = fromJson<MessageId>("messageId", obj["messageId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._messageId = *res0;
    // "senderSessionId": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("senderSessionId") && !obj["senderSessionId"].isNull()) {
            const auto senderSessionIdRes0 = fromJson<SessionId>("senderSessionId", obj["senderSessionId"]);
            if (!senderSessionIdRes0)
                return Utils::ResultError(senderSessionIdRes0.error());
            result._senderSessionId = *senderSessionIdRes0;
        }
        return {};
    }();
    // "recipientSessionId": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("recipientSessionId") && !obj["recipientSessionId"].isNull()) {
            const auto recipientSessionIdRes0 = fromJson<SessionId>("recipientSessionId", obj["recipientSessionId"]);
            if (!recipientSessionIdRes0)
                return Utils::ResultError(recipientSessionIdRes0.error());
            result._recipientSessionId = *recipientSessionIdRes0;
        }
        return {};
    }();
    // "senderMessageId": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("senderMessageId") && !obj["senderMessageId"].isNull()) {
            const auto senderMessageIdRes0 = fromJson<MessageId>("senderMessageId", obj["senderMessageId"]);
            if (!senderMessageIdRes0)
                return Utils::ResultError(senderMessageIdRes0.error());
            result._senderMessageId = *senderMessageIdRes0;
        }
        return {};
    }();
    // "recipientMessageId": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("recipientMessageId") && !obj["recipientMessageId"].isNull()) {
            const auto recipientMessageIdRes0 = fromJson<MessageId>("recipientMessageId", obj["recipientMessageId"]);
            if (!recipientMessageIdRes0)
                return Utils::ResultError(recipientMessageIdRes0.error());
            result._recipientMessageId = *recipientMessageIdRes0;
        }
        return {};
    }();
    if (obj.contains("content"))
        if (!obj["content"].isNull()) {
            result._content = obj.value("content").toArray();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionMessage &data)
{
    QJsonObject obj{{"messageId", data._messageId}};
    if (data._senderSessionId.has_value())
        obj.insert("senderSessionId", *data._senderSessionId);
    if (data._recipientSessionId.has_value())
        obj.insert("recipientSessionId", *data._recipientSessionId);
    if (data._senderMessageId.has_value())
        obj.insert("senderMessageId", *data._senderMessageId);
    if (data._recipientMessageId.has_value())
        obj.insert("recipientMessageId", *data._recipientMessageId);
    if (data._content.has_value())
        obj.insert("content", *data._content);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionMessageChunk> fromJson<SessionMessageChunk>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionMessageChunk");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("messageId"))
        return Utils::ResultError("Missing required field: messageId");
    if (!obj["messageId"].isString())
        return Utils::ResultError("Invalid type for field: messageId");
    if (!obj.contains("content"))
        return Utils::ResultError("Missing required field: content");
    SessionMessageChunk result;
    const auto res0 = fromJson<MessageId>("messageId", obj["messageId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._messageId = *res0;
    const auto res1 = fromJson<ContentBlock>("content", obj["content"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._content = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionMessageChunk &data)
{
    QJsonObject obj{
        {"messageId", data._messageId},
        {"content", toJsonValue(data._content)}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ErrorStopReason> fromJson<ErrorStopReason>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ErrorStopReason");
    const QJsonObject obj = val.toObject();
    ErrorStopReason result;
    // "error": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("error") && !obj["error"].isNull()) {
            const auto errorRes0 = fromJson<Error>("error", obj["error"]);
            if (!errorRes0)
                return Utils::ResultError(errorRes0.error());
            result._error = *errorRes0;
        }
        return {};
    }();
    return result;
}

QJsonObject toJson(const ErrorStopReason &data)
{
    QJsonObject obj;
    if (data._error.has_value())
        obj.insert("error", toJson(*data._error));
    return obj;
}

template<>
Utils::Result<IdleStateUpdate> fromJson<IdleStateUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for IdleStateUpdate");
    const QJsonObject obj = val.toObject();
    IdleStateUpdate result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    if (obj.contains("stopReason"))
        if (!obj["stopReason"].isNull()) {
            result._stopReason = obj.value("stopReason").toString();
        }
    {
        const QSet<QString> knownKeys{"_meta", "stopReason"};
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!knownKeys.contains(it.key()))
                result._additionalProperties.insert(it.key(), it.value());
        }
    }
    return result;
}

QJsonObject toJson(const IdleStateUpdate &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    if (data._stopReason.has_value())
        obj.insert("stopReason", *data._stopReason);
    for (auto it = data._additionalProperties.constBegin(); it != data._additionalProperties.constEnd(); ++it)
        obj.insert(it.key(), it.value());
    return obj;
}

template<>
Utils::Result<RequiresActionStateUpdate> fromJson<RequiresActionStateUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for RequiresActionStateUpdate");
    const QJsonObject obj = val.toObject();
    RequiresActionStateUpdate result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const RequiresActionStateUpdate &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<RunningStateUpdate> fromJson<RunningStateUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for RunningStateUpdate");
    const QJsonObject obj = val.toObject();
    RunningStateUpdate result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const RunningStateUpdate &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<UnknownStateUpdate> fromJson<UnknownStateUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for UnknownStateUpdate");
    const QJsonObject obj = val.toObject();
    UnknownStateUpdate result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const UnknownStateUpdate &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<StateUpdate> fromJson<StateUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid StateUpdate: expected object");
    const QString dispatchValue = val.toObject().value("state").toString();
    if (dispatchValue == "running") {
        const auto res0 = fromJson<RunningStateUpdate>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        return StateUpdate(*res0);
    }
    else if (dispatchValue == "idle") {
        const auto res1 = fromJson<IdleStateUpdate>(val);
        if (!res1)
            return Utils::ResultError(res1.error());
        return StateUpdate(*res1);
    }
    else if (dispatchValue == "requires_action") {
        const auto res2 = fromJson<RequiresActionStateUpdate>(val);
        if (!res2)
            return Utils::ResultError(res2.error());
        return StateUpdate(*res2);
    }
    else if (dispatchValue == "unknown") {
        const auto res3 = fromJson<UnknownStateUpdate>(val);
        if (!res3)
            return Utils::ResultError(res3.error());
        return StateUpdate(*res3);
    }
    if (dispatchValue.isEmpty())
        return Utils::ResultError("Invalid StateUpdate: missing state");
    return StateUpdate(val.toObject());  // open union: preserve unknown variants raw
}

QString dispatchValue(const StateUpdate &val)
{
    return std::visit([](const auto &v) -> QString {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, RunningStateUpdate>) return "running";
        else if constexpr (std::is_same_v<T, IdleStateUpdate>) return "idle";
        else if constexpr (std::is_same_v<T, RequiresActionStateUpdate>) return "requires_action";
        else if constexpr (std::is_same_v<T, UnknownStateUpdate>) return "unknown";
        else if constexpr (std::is_same_v<T, QJsonObject>) return v.value("state").toString();
        return {};
    }, val);
}

QJsonObject toJson(const StateUpdate &val)
{
    QJsonObject obj = std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QJsonObject>) {
            return v;
        } else {
            return toJson(v);
        }
    }, val);
    obj.insert("state", dispatchValue(val));
    return obj;
}

QJsonValue toJsonValue(const StateUpdate &val)
{
    return toJson(val);
}

template<>
Utils::Result<SessionCancelCapabilities> fromJson<SessionCancelCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionCancelCapabilities");
    const QJsonObject obj = val.toObject();
    SessionCancelCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionCancelCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SubagentSessionCapabilities> fromJson<SubagentSessionCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SubagentSessionCapabilities");
    const QJsonObject obj = val.toObject();
    SubagentSessionCapabilities result;
    // "cancel": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("cancel") && !obj["cancel"].isNull()) {
            const auto cancelRes0 = fromJson<SessionCancelCapabilities>("cancel", obj["cancel"]);
            if (!cancelRes0)
                return Utils::ResultError(cancelRes0.error());
            result._cancel = *cancelRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SubagentSessionCapabilities &data)
{
    QJsonObject obj;
    if (data._cancel.has_value())
        obj.insert("cancel", toJson(*data._cancel));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SubagentUpdate> fromJson<SubagentUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SubagentUpdate");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    SubagentUpdate result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    if (obj.contains("title"))
        if (!obj["title"].isNull()) {
            result._title = obj.value("title").toString();
        }
    if (obj.contains("description"))
        if (!obj["description"].isNull()) {
            result._description = obj.value("description").toString();
        }
    // "capabilities": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("capabilities") && !obj["capabilities"].isNull()) {
            const auto capabilitiesRes0 = fromJson<SubagentSessionCapabilities>("capabilities", obj["capabilities"]);
            if (!capabilitiesRes0)
                return Utils::ResultError(capabilitiesRes0.error());
            result._capabilities = *capabilitiesRes0;
        }
        return {};
    }();
    // "state": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("state") && !obj["state"].isNull()) {
            const auto stateRes0 = fromJson<StateUpdate>("state", obj["state"]);
            if (!stateRes0)
                return Utils::ResultError(stateRes0.error());
            result._state = *stateRes0;
        }
        return {};
    }();
    if (obj.contains("cwd"))
        if (!obj["cwd"].isNull()) {
            result._cwd = obj.value("cwd").toString();
        }
    if (obj.contains("additionalDirectories"))
        if (!obj["additionalDirectories"].isNull()) {
            result._additionalDirectories = obj.value("additionalDirectories").toArray();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SubagentUpdate &data)
{
    QJsonObject obj{{"sessionId", data._sessionId}};
    if (data._title.has_value())
        obj.insert("title", *data._title);
    if (data._description.has_value())
        obj.insert("description", *data._description);
    if (data._capabilities.has_value())
        obj.insert("capabilities", toJson(*data._capabilities));
    if (data._state.has_value())
        obj.insert("state", toJsonValue(*data._state));
    if (data._cwd.has_value())
        obj.insert("cwd", *data._cwd);
    if (data._additionalDirectories.has_value())
        obj.insert("additionalDirectories", *data._additionalDirectories);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ToolCall> fromJson<ToolCall>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ToolCall");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("toolCallId"))
        return Utils::ResultError("Missing required field: toolCallId");
    if (!obj["toolCallId"].isString())
        return Utils::ResultError("Invalid type for field: toolCallId");
    if (!obj.contains("title"))
        return Utils::ResultError("Missing required field: title");
    if (!obj["title"].isString())
        return Utils::ResultError("Invalid type for field: title");
    ToolCall result;
    const auto res0 = fromJson<ToolCallId>("toolCallId", obj["toolCallId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._toolCallId = *res0;
    result._title = obj.value("title").toString();
    if (obj.contains("name"))
        if (!obj["name"].isNull()) {
            result._name = obj.value("name").toString();
        }
    // "kind": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("kind")) {
            const auto kindRes0 = fromJson<ToolKind>("kind", obj["kind"]);
            if (!kindRes0)
                return Utils::ResultError(kindRes0.error());
            result._kind = *kindRes0;
        }
        return {};
    }();
    // "status": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("status")) {
            const auto statusRes0 = fromJson<ToolCallStatus>("status", obj["status"]);
            if (!statusRes0)
                return Utils::ResultError(statusRes0.error());
            result._status = *statusRes0;
        }
        return {};
    }();
    if (obj.contains("content") && obj["content"].isArray()) {
        const QJsonArray arr = obj["content"].toArray();
        QList<ToolCallContent> list_content;
        for (const QJsonValue &v : arr) {
            const auto contentItem = fromJson<ToolCallContent>("content", v);
            if (!contentItem)
                continue;
            list_content.append(*contentItem);
        }
        result._content = list_content;
    }
    if (obj.contains("locations") && obj["locations"].isArray()) {
        const QJsonArray arr = obj["locations"].toArray();
        QList<ToolCallLocation> list_locations;
        for (const QJsonValue &v : arr) {
            const auto locationsItem = fromJson<ToolCallLocation>("locations", v);
            if (!locationsItem)
                continue;
            list_locations.append(*locationsItem);
        }
        result._locations = list_locations;
    }
    if (obj.contains("rawInput"))
        result._rawInput = obj.value("rawInput");
    if (obj.contains("rawOutput"))
        result._rawOutput = obj.value("rawOutput");
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ToolCall &data)
{
    QJsonObject obj{
        {"toolCallId", data._toolCallId},
        {"title", data._title}
    };
    if (data._name.has_value())
        obj.insert("name", *data._name);
    if (data._kind.has_value())
        obj.insert("kind", toJsonValue(*data._kind));
    if (data._status.has_value())
        obj.insert("status", toJsonValue(*data._status));
    if (data._content.has_value()) {
        QJsonArray arr_content;
        for (const auto &v : *data._content) arr_content.append(toJsonValue(v));
        obj.insert("content", arr_content);
    }
    if (data._locations.has_value()) {
        QJsonArray arr_locations;
        for (const auto &v : *data._locations) arr_locations.append(toJson(v));
        obj.insert("locations", arr_locations);
    }
    if (data._rawInput.has_value())
        obj.insert("rawInput", *data._rawInput);
    if (data._rawOutput.has_value())
        obj.insert("rawOutput", *data._rawOutput);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<Cost> fromJson<Cost>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for Cost");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("amount"))
        return Utils::ResultError("Missing required field: amount");
    if (!obj["amount"].isDouble())
        return Utils::ResultError("Invalid type for field: amount");
    if (!obj.contains("currency"))
        return Utils::ResultError("Missing required field: currency");
    if (!obj["currency"].isString())
        return Utils::ResultError("Invalid type for field: currency");
    Cost result;
    result._amount = obj.value("amount").toDouble();
    result._currency = obj.value("currency").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const Cost &data)
{
    QJsonObject obj{
        {"amount", data._amount},
        {"currency", data._currency}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<UsageUpdate> fromJson<UsageUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for UsageUpdate");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("used"))
        return Utils::ResultError("Missing required field: used");
    if (!obj["used"].isDouble())
        return Utils::ResultError("Invalid type for field: used");
    if (!obj.contains("size"))
        return Utils::ResultError("Missing required field: size");
    if (!obj["size"].isDouble())
        return Utils::ResultError("Invalid type for field: size");
    UsageUpdate result;
    result._used = obj.value("used").toInt();
    result._size = obj.value("size").toInt();
    // "cost": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("cost") && !obj["cost"].isNull()) {
            const auto costRes0 = fromJson<Cost>("cost", obj["cost"]);
            if (!costRes0)
                return Utils::ResultError(costRes0.error());
            result._cost = *costRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const UsageUpdate &data)
{
    QJsonObject obj{
        {"used", data._used},
        {"size", data._size}
    };
    if (data._cost.has_value())
        obj.insert("cost", toJson(*data._cost));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionUpdate> fromJson<SessionUpdate>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid SessionUpdate: expected object");
    const QJsonObject obj = val.toObject();
    const QString kind = obj.value("sessionUpdate").toString();
    SessionUpdate result;
    result._kind = kind;
    if (kind == "user_message_chunk") {
        const auto res0 = fromJson<ContentChunk>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        result._value = *res0;
    }
    else if (kind == "agent_message_chunk") {
        const auto res1 = fromJson<ContentChunk>(val);
        if (!res1)
            return Utils::ResultError(res1.error());
        result._value = *res1;
    }
    else if (kind == "agent_thought_chunk") {
        const auto res2 = fromJson<ContentChunk>(val);
        if (!res2)
            return Utils::ResultError(res2.error());
        result._value = *res2;
    }
    else if (kind == "tool_call") {
        const auto res3 = fromJson<ToolCall>(val);
        if (!res3)
            return Utils::ResultError(res3.error());
        result._value = *res3;
    }
    else if (kind == "tool_call_update") {
        const auto res4 = fromJson<ToolCallUpdate>(val);
        if (!res4)
            return Utils::ResultError(res4.error());
        result._value = *res4;
    }
    else if (kind == "plan") {
        const auto res5 = fromJson<Plan>(val);
        if (!res5)
            return Utils::ResultError(res5.error());
        result._value = *res5;
    }
    else if (kind == "plan_update") {
        const auto res6 = fromJson<PlanUpdate>(val);
        if (!res6)
            return Utils::ResultError(res6.error());
        result._value = *res6;
    }
    else if (kind == "plan_removed") {
        const auto res7 = fromJson<PlanRemoved>(val);
        if (!res7)
            return Utils::ResultError(res7.error());
        result._value = *res7;
    }
    else if (kind == "available_commands_update") {
        const auto res8 = fromJson<AvailableCommandsUpdate>(val);
        if (!res8)
            return Utils::ResultError(res8.error());
        result._value = *res8;
    }
    else if (kind == "current_mode_update") {
        const auto res9 = fromJson<CurrentModeUpdate>(val);
        if (!res9)
            return Utils::ResultError(res9.error());
        result._value = *res9;
    }
    else if (kind == "config_option_update") {
        const auto res10 = fromJson<ConfigOptionUpdate>(val);
        if (!res10)
            return Utils::ResultError(res10.error());
        result._value = *res10;
    }
    else if (kind == "session_info_update") {
        const auto res11 = fromJson<SessionInfoUpdate>(val);
        if (!res11)
            return Utils::ResultError(res11.error());
        result._value = *res11;
    }
    else if (kind == "usage_update") {
        const auto res12 = fromJson<UsageUpdate>(val);
        if (!res12)
            return Utils::ResultError(res12.error());
        result._value = *res12;
    }
    else if (kind == "notice") {
        const auto res13 = fromJson<Notice>(val);
        if (!res13)
            return Utils::ResultError(res13.error());
        result._value = *res13;
    }
    else if (kind == "compaction_update") {
        const auto res14 = fromJson<CompactionUpdate>(val);
        if (!res14)
            return Utils::ResultError(res14.error());
        result._value = *res14;
    }
    else if (kind == "compaction_summary_chunk") {
        const auto res15 = fromJson<CompactionSummaryChunk>(val);
        if (!res15)
            return Utils::ResultError(res15.error());
        result._value = *res15;
    }
    else if (kind == "subagent_update") {
        const auto res16 = fromJson<SubagentUpdate>(val);
        if (!res16)
            return Utils::ResultError(res16.error());
        result._value = *res16;
    }
    else if (kind == "session_message") {
        const auto res17 = fromJson<SessionMessage>(val);
        if (!res17)
            return Utils::ResultError(res17.error());
        result._value = *res17;
    }
    else if (kind == "session_message_chunk") {
        const auto res18 = fromJson<SessionMessageChunk>(val);
        if (!res18)
            return Utils::ResultError(res18.error());
        result._value = *res18;
    }
    else
        return Utils::ResultError("Invalid SessionUpdate: unknown sessionUpdate \"" + kind + "\"");
    return result;
}

QJsonObject toJson(const SessionUpdate &data)
{
    QJsonObject obj = std::visit([](const auto &v) -> QJsonObject {
        return toJson(v);
    }, data._value);
    obj.insert("sessionUpdate", data._kind);
    return obj;
}

QJsonValue toJsonValue(const SessionUpdate &val)
{
    return toJson(val);
}

template<>
Utils::Result<SessionNotification> fromJson<SessionNotification>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionNotification");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("update"))
        return Utils::ResultError("Missing required field: update");
    SessionNotification result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    const auto res1 = fromJson<SessionUpdate>("update", obj["update"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._update = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionNotification &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"update", toJsonValue(data._update)}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AgentNotification> fromJson<AgentNotification>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AgentNotification");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("method"))
        return Utils::ResultError("Missing required field: method");
    if (!obj["method"].isString())
        return Utils::ResultError("Invalid type for field: method");
    AgentNotification result;
    result._method = obj.value("method").toString();
    if (obj.contains("params"))
        result._params = obj.value("params").toString();
    return result;
}

QJsonObject toJson(const AgentNotification &data)
{
    QJsonObject obj{{"method", data._method}};
    if (data._params.has_value())
        obj.insert("params", *data._params);
    return obj;
}

template<>
Utils::Result<AuthenticateRequest> fromJson<AuthenticateRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AuthenticateRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("methodId"))
        return Utils::ResultError("Missing required field: methodId");
    if (!obj["methodId"].isString())
        return Utils::ResultError("Invalid type for field: methodId");
    AuthenticateRequest result;
    const auto res0 = fromJson<AuthMethodId>("methodId", obj["methodId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._methodId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const AuthenticateRequest &data)
{
    QJsonObject obj{{"methodId", data._methodId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<CloseSessionRequest> fromJson<CloseSessionRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CloseSessionRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    CloseSessionRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const CloseSessionRequest &data)
{
    QJsonObject obj{{"sessionId", data._sessionId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<DeleteSessionRequest> fromJson<DeleteSessionRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for DeleteSessionRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    DeleteSessionRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const DeleteSessionRequest &data)
{
    QJsonObject obj{{"sessionId", data._sessionId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<AuthCapabilities> fromJson<AuthCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for AuthCapabilities");
    const QJsonObject obj = val.toObject();
    AuthCapabilities result;
    if (obj.contains("terminal"))
        result._terminal = obj.value("terminal").toBool();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const AuthCapabilities &data)
{
    QJsonObject obj;
    if (data._terminal.has_value())
        obj.insert("terminal", *data._terminal);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<BooleanConfigOptionCapabilities> fromJson<BooleanConfigOptionCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for BooleanConfigOptionCapabilities");
    const QJsonObject obj = val.toObject();
    BooleanConfigOptionCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const BooleanConfigOptionCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SessionConfigOptionsCapabilities> fromJson<SessionConfigOptionsCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SessionConfigOptionsCapabilities");
    const QJsonObject obj = val.toObject();
    SessionConfigOptionsCapabilities result;
    // "boolean": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("boolean") && !obj["boolean"].isNull()) {
            const auto booleanRes0 = fromJson<BooleanConfigOptionCapabilities>("boolean", obj["boolean"]);
            if (!booleanRes0)
                return Utils::ResultError(booleanRes0.error());
            result._boolean = *booleanRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SessionConfigOptionsCapabilities &data)
{
    QJsonObject obj;
    if (data._boolean.has_value())
        obj.insert("boolean", toJson(*data._boolean));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ClientSessionCapabilities> fromJson<ClientSessionCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ClientSessionCapabilities");
    const QJsonObject obj = val.toObject();
    ClientSessionCapabilities result;
    // "compaction": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("compaction") && !obj["compaction"].isNull()) {
            const auto compactionRes0 = fromJson<CompactionCapabilities>("compaction", obj["compaction"]);
            if (!compactionRes0)
                return Utils::ResultError(compactionRes0.error());
            result._compaction = *compactionRes0;
        }
        return {};
    }();
    // "configOptions": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("configOptions") && !obj["configOptions"].isNull()) {
            const auto configOptionsRes0 = fromJson<SessionConfigOptionsCapabilities>("configOptions", obj["configOptions"]);
            if (!configOptionsRes0)
                return Utils::ResultError(configOptionsRes0.error());
            result._configOptions = *configOptionsRes0;
        }
        return {};
    }();
    // "notices": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("notices") && !obj["notices"].isNull()) {
            const auto noticesRes0 = fromJson<NoticeCapabilities>("notices", obj["notices"]);
            if (!noticesRes0)
                return Utils::ResultError(noticesRes0.error());
            result._notices = *noticesRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ClientSessionCapabilities &data)
{
    QJsonObject obj;
    if (data._compaction.has_value())
        obj.insert("compaction", toJson(*data._compaction));
    if (data._configOptions.has_value())
        obj.insert("configOptions", toJson(*data._configOptions));
    if (data._notices.has_value())
        obj.insert("notices", toJson(*data._notices));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ElicitationFormCapabilities> fromJson<ElicitationFormCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ElicitationFormCapabilities");
    const QJsonObject obj = val.toObject();
    ElicitationFormCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ElicitationFormCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ElicitationUrlCapabilities> fromJson<ElicitationUrlCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ElicitationUrlCapabilities");
    const QJsonObject obj = val.toObject();
    ElicitationUrlCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ElicitationUrlCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ElicitationCapabilities> fromJson<ElicitationCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ElicitationCapabilities");
    const QJsonObject obj = val.toObject();
    ElicitationCapabilities result;
    // "form": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("form") && !obj["form"].isNull()) {
            const auto formRes0 = fromJson<ElicitationFormCapabilities>("form", obj["form"]);
            if (!formRes0)
                return Utils::ResultError(formRes0.error());
            result._form = *formRes0;
        }
        return {};
    }();
    // "url": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("url") && !obj["url"].isNull()) {
            const auto urlRes0 = fromJson<ElicitationUrlCapabilities>("url", obj["url"]);
            if (!urlRes0)
                return Utils::ResultError(urlRes0.error());
            result._url = *urlRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ElicitationCapabilities &data)
{
    QJsonObject obj;
    if (data._form.has_value())
        obj.insert("form", toJson(*data._form));
    if (data._url.has_value())
        obj.insert("url", toJson(*data._url));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<FileSystemCapabilities> fromJson<FileSystemCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for FileSystemCapabilities");
    const QJsonObject obj = val.toObject();
    FileSystemCapabilities result;
    if (obj.contains("readTextFile"))
        result._readTextFile = obj.value("readTextFile").toBool();
    if (obj.contains("writeTextFile"))
        result._writeTextFile = obj.value("writeTextFile").toBool();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const FileSystemCapabilities &data)
{
    QJsonObject obj;
    if (data._readTextFile.has_value())
        obj.insert("readTextFile", *data._readTextFile);
    if (data._writeTextFile.has_value())
        obj.insert("writeTextFile", *data._writeTextFile);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<PlanCapabilities> fromJson<PlanCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for PlanCapabilities");
    const QJsonObject obj = val.toObject();
    PlanCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const PlanCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SubagentCapabilities> fromJson<SubagentCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SubagentCapabilities");
    const QJsonObject obj = val.toObject();
    SubagentCapabilities result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SubagentCapabilities &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ClientCapabilities> fromJson<ClientCapabilities>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ClientCapabilities");
    const QJsonObject obj = val.toObject();
    ClientCapabilities result;
    // "fs": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("fs") && obj["fs"].isObject()) {
            const auto fsRes0 = fromJson<FileSystemCapabilities>("fs", obj["fs"]);
            if (!fsRes0)
                return Utils::ResultError(fsRes0.error());
            result._fs = *fsRes0;
        }
        return {};
    }();
    if (obj.contains("terminal"))
        result._terminal = obj.value("terminal").toBool();
    // "session": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("session") && !obj["session"].isNull()) {
            const auto sessionRes0 = fromJson<ClientSessionCapabilities>("session", obj["session"]);
            if (!sessionRes0)
                return Utils::ResultError(sessionRes0.error());
            result._session = *sessionRes0;
        }
        return {};
    }();
    // "subagents": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("subagents") && !obj["subagents"].isNull()) {
            const auto subagentsRes0 = fromJson<SubagentCapabilities>("subagents", obj["subagents"]);
            if (!subagentsRes0)
                return Utils::ResultError(subagentsRes0.error());
            result._subagents = *subagentsRes0;
        }
        return {};
    }();
    // "plan": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("plan") && !obj["plan"].isNull()) {
            const auto planRes0 = fromJson<PlanCapabilities>("plan", obj["plan"]);
            if (!planRes0)
                return Utils::ResultError(planRes0.error());
            result._plan = *planRes0;
        }
        return {};
    }();
    // "auth": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("auth") && obj["auth"].isObject()) {
            const auto authRes0 = fromJson<AuthCapabilities>("auth", obj["auth"]);
            if (!authRes0)
                return Utils::ResultError(authRes0.error());
            result._auth = *authRes0;
        }
        return {};
    }();
    // "elicitation": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("elicitation") && !obj["elicitation"].isNull()) {
            const auto elicitationRes0 = fromJson<ElicitationCapabilities>("elicitation", obj["elicitation"]);
            if (!elicitationRes0)
                return Utils::ResultError(elicitationRes0.error());
            result._elicitation = *elicitationRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ClientCapabilities &data)
{
    QJsonObject obj;
    if (data._fs.has_value())
        obj.insert("fs", toJson(*data._fs));
    if (data._terminal.has_value())
        obj.insert("terminal", *data._terminal);
    if (data._session.has_value())
        obj.insert("session", toJson(*data._session));
    if (data._subagents.has_value())
        obj.insert("subagents", toJson(*data._subagents));
    if (data._plan.has_value())
        obj.insert("plan", toJson(*data._plan));
    if (data._auth.has_value())
        obj.insert("auth", toJson(*data._auth));
    if (data._elicitation.has_value())
        obj.insert("elicitation", toJson(*data._elicitation));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<InitializeRequest> fromJson<InitializeRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for InitializeRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("protocolVersion"))
        return Utils::ResultError("Missing required field: protocolVersion");
    if (!obj["protocolVersion"].isDouble())
        return Utils::ResultError("Invalid type for field: protocolVersion");
    InitializeRequest result;
    const auto res0 = fromJson<ProtocolVersion>("protocolVersion", obj["protocolVersion"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._protocolVersion = *res0;
    // "clientCapabilities": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("clientCapabilities") && obj["clientCapabilities"].isObject()) {
            const auto clientCapabilitiesRes0 = fromJson<ClientCapabilities>("clientCapabilities", obj["clientCapabilities"]);
            if (!clientCapabilitiesRes0)
                return Utils::ResultError(clientCapabilitiesRes0.error());
            result._clientCapabilities = *clientCapabilitiesRes0;
        }
        return {};
    }();
    // "clientInfo": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("clientInfo") && !obj["clientInfo"].isNull()) {
            const auto clientInfoRes0 = fromJson<Implementation>("clientInfo", obj["clientInfo"]);
            if (!clientInfoRes0)
                return Utils::ResultError(clientInfoRes0.error());
            result._clientInfo = *clientInfoRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const InitializeRequest &data)
{
    QJsonObject obj{{"protocolVersion", data._protocolVersion}};
    if (data._clientCapabilities.has_value())
        obj.insert("clientCapabilities", toJson(*data._clientCapabilities));
    if (data._clientInfo.has_value())
        obj.insert("clientInfo", toJson(*data._clientInfo));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ListSessionsRequest> fromJson<ListSessionsRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ListSessionsRequest");
    const QJsonObject obj = val.toObject();
    ListSessionsRequest result;
    if (obj.contains("cwd"))
        if (!obj["cwd"].isNull()) {
            result._cwd = obj.value("cwd").toString();
        }
    if (obj.contains("cursor"))
        if (!obj["cursor"].isNull()) {
            result._cursor = obj.value("cursor").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ListSessionsRequest &data)
{
    QJsonObject obj;
    if (data._cwd.has_value())
        obj.insert("cwd", *data._cwd);
    if (data._cursor.has_value())
        obj.insert("cursor", *data._cursor);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<HttpHeader> fromJson<HttpHeader>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for HttpHeader");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    if (!obj.contains("value"))
        return Utils::ResultError("Missing required field: value");
    if (!obj["value"].isString())
        return Utils::ResultError("Invalid type for field: value");
    HttpHeader result;
    result._name = obj.value("name").toString();
    result._value = obj.value("value").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const HttpHeader &data)
{
    QJsonObject obj{
        {"name", data._name},
        {"value", data._value}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<McpServerHttp> fromJson<McpServerHttp>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for McpServerHttp");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    if (!obj.contains("url"))
        return Utils::ResultError("Missing required field: url");
    if (!obj["url"].isString())
        return Utils::ResultError("Invalid type for field: url");
    if (!obj.contains("headers"))
        return Utils::ResultError("Missing required field: headers");
    if (!obj["headers"].isArray())
        return Utils::ResultError("Invalid type for field: headers");
    McpServerHttp result;
    result._name = obj.value("name").toString();
    result._url = obj.value("url").toString();
    {
        const QJsonArray arr = obj["headers"].toArray();
        for (const QJsonValue &v : arr) {
            const auto res0 = fromJson<HttpHeader>("headers", v);
            if (!res0)
                return Utils::ResultError(res0.error());
            result._headers.append(*res0);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const McpServerHttp &data)
{
    QJsonObject obj{
        {"name", data._name},
        {"url", data._url}
    };
    QJsonArray arr_headers;
    for (const auto &v : data._headers) arr_headers.append(toJson(v));
    obj.insert("headers", arr_headers);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<McpServerSse> fromJson<McpServerSse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for McpServerSse");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    if (!obj.contains("url"))
        return Utils::ResultError("Missing required field: url");
    if (!obj["url"].isString())
        return Utils::ResultError("Invalid type for field: url");
    if (!obj.contains("headers"))
        return Utils::ResultError("Missing required field: headers");
    if (!obj["headers"].isArray())
        return Utils::ResultError("Invalid type for field: headers");
    McpServerSse result;
    result._name = obj.value("name").toString();
    result._url = obj.value("url").toString();
    {
        const QJsonArray arr = obj["headers"].toArray();
        for (const QJsonValue &v : arr) {
            const auto res0 = fromJson<HttpHeader>("headers", v);
            if (!res0)
                return Utils::ResultError(res0.error());
            result._headers.append(*res0);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const McpServerSse &data)
{
    QJsonObject obj{
        {"name", data._name},
        {"url", data._url}
    };
    QJsonArray arr_headers;
    for (const auto &v : data._headers) arr_headers.append(toJson(v));
    obj.insert("headers", arr_headers);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<McpServerStdio> fromJson<McpServerStdio>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for McpServerStdio");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("name"))
        return Utils::ResultError("Missing required field: name");
    if (!obj["name"].isString())
        return Utils::ResultError("Invalid type for field: name");
    if (!obj.contains("command"))
        return Utils::ResultError("Missing required field: command");
    if (!obj["command"].isString())
        return Utils::ResultError("Invalid type for field: command");
    if (!obj.contains("args"))
        return Utils::ResultError("Missing required field: args");
    if (!obj["args"].isArray())
        return Utils::ResultError("Invalid type for field: args");
    if (!obj.contains("env"))
        return Utils::ResultError("Missing required field: env");
    if (!obj["env"].isArray())
        return Utils::ResultError("Invalid type for field: env");
    McpServerStdio result;
    result._name = obj.value("name").toString();
    result._command = obj.value("command").toString();
    {
        const QJsonArray arr = obj["args"].toArray();
        for (const QJsonValue &v : arr) {
            result._args.append(v.toString());
        }
    }
    {
        const QJsonArray arr = obj["env"].toArray();
        for (const QJsonValue &v : arr) {
            const auto res0 = fromJson<EnvVariable>("env", v);
            if (!res0)
                return Utils::ResultError(res0.error());
            result._env.append(*res0);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const McpServerStdio &data)
{
    QJsonObject obj{
        {"name", data._name},
        {"command", data._command}
    };
    QJsonArray arr_args;
    for (const auto &v : data._args) arr_args.append(v);
    obj.insert("args", arr_args);
    QJsonArray arr_env;
    for (const auto &v : data._env) arr_env.append(toJson(v));
    obj.insert("env", arr_env);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<McpServer> fromJson<McpServer>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid McpServer: expected object");
    const QString dispatchValue = val.toObject().value("type").toString();
    if (dispatchValue == "http") {
        const auto res0 = fromJson<McpServerHttp>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        return McpServer(*res0);
    }
    else if (dispatchValue == "sse") {
        const auto res1 = fromJson<McpServerSse>(val);
        if (!res1)
            return Utils::ResultError(res1.error());
        return McpServer(*res1);
    }
    else if (dispatchValue == "stdio") {
        const auto res2 = fromJson<McpServerStdio>(val);
        if (!res2)
            return Utils::ResultError(res2.error());
        return McpServer(*res2);
    }
    if (dispatchValue.isEmpty()) {
        const auto res3 = fromJson<McpServerStdio>(val);
        if (!res3)
            return Utils::ResultError(res3.error());
        return McpServer(*res3);
    }
    return Utils::ResultError("Invalid McpServer: unknown type \"" + dispatchValue + "\"");
}

QString dispatchValue(const McpServer &val)
{
    return std::visit([](const auto &v) -> QString {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, McpServerHttp>) return "http";
        else if constexpr (std::is_same_v<T, McpServerSse>) return "sse";
        else if constexpr (std::is_same_v<T, McpServerStdio>) return "stdio";
        return {};
    }, val);
}

QJsonObject toJson(const McpServer &val)
{
    QJsonObject obj = std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QJsonObject>) {
            return v;
        } else {
            return toJson(v);
        }
    }, val);
    obj.insert("type", dispatchValue(val));
    return obj;
}

QJsonValue toJsonValue(const McpServer &val)
{
    return toJson(val);
}

QString name(const McpServer &val)
{
    return std::visit([](const auto &v) -> QString { return v._name; }, val);
}

QString toString(SystemPromptMode v)
{
    switch(v) {
        case SystemPromptMode::append: return "append";
        case SystemPromptMode::override_: return "override";
    }
    return {};
}

template<>
Utils::Result<SystemPromptMode> fromJson<SystemPromptMode>(const QJsonValue &val)
{
    if (!val.isString())
        return Utils::ResultError("Expected JSON string for SystemPromptMode");
    const QString str = val.toString();
    if (str == "append") return SystemPromptMode::append;
    if (str == "override") return SystemPromptMode::override_;
    return Utils::ResultError("Invalid SystemPromptMode value: " + str);
}

QJsonValue toJsonValue(const SystemPromptMode &v)
{
    return toString(v);
}

template<>
Utils::Result<SystemPrompt> fromJson<SystemPrompt>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SystemPrompt");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("mode"))
        return Utils::ResultError("Missing required field: mode");
    if (!obj.contains("content"))
        return Utils::ResultError("Missing required field: content");
    if (!obj["content"].isArray())
        return Utils::ResultError("Invalid type for field: content");
    SystemPrompt result;
    const auto res0 = fromJson<SystemPromptMode>("mode", obj["mode"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._mode = *res0;
    {
        const QJsonArray arr = obj["content"].toArray();
        for (const QJsonValue &v : arr) {
            const auto res1 = fromJson<ContentBlock>("content", v);
            if (!res1)
                return Utils::ResultError(res1.error());
            result._content.append(*res1);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SystemPrompt &data)
{
    QJsonObject obj{{"mode", toJsonValue(data._mode)}};
    QJsonArray arr_content;
    for (const auto &v : data._content) arr_content.append(toJsonValue(v));
    obj.insert("content", arr_content);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<LoadSessionRequest> fromJson<LoadSessionRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for LoadSessionRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("mcpServers"))
        return Utils::ResultError("Missing required field: mcpServers");
    if (!obj["mcpServers"].isArray())
        return Utils::ResultError("Invalid type for field: mcpServers");
    if (!obj.contains("cwd"))
        return Utils::ResultError("Missing required field: cwd");
    if (!obj["cwd"].isString())
        return Utils::ResultError("Invalid type for field: cwd");
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    LoadSessionRequest result;
    {
        const QJsonArray arr = obj["mcpServers"].toArray();
        for (const QJsonValue &v : arr) {
            const auto res0 = fromJson<McpServer>("mcpServers", v);
            if (!res0)
                return Utils::ResultError(res0.error());
            result._mcpServers.append(*res0);
        }
    }
    result._cwd = obj.value("cwd").toString();
    if (obj.contains("additionalDirectories") && obj["additionalDirectories"].isArray()) {
        const QJsonArray arr = obj["additionalDirectories"].toArray();
        QStringList list_additionalDirectories;
        for (const QJsonValue &v : arr) {
            list_additionalDirectories.append(v.toString());
        }
        result._additionalDirectories = list_additionalDirectories;
    }
    const auto res1 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._sessionId = *res1;
    if (obj.contains("systemPrompt") && !obj["systemPrompt"].isNull()) {
        const auto res2 = fromJson<SystemPrompt>("systemPrompt", obj["systemPrompt"]);
        if (!res2)
            return Utils::ResultError(res2.error());
        result._systemPrompt = *res2;
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const LoadSessionRequest &data)
{
    QJsonObject obj{
        {"cwd", data._cwd},
        {"sessionId", data._sessionId}
    };
    QJsonArray arr_mcpServers;
    for (const auto &v : data._mcpServers) arr_mcpServers.append(toJsonValue(v));
    obj.insert("mcpServers", arr_mcpServers);
    if (data._additionalDirectories.has_value()) {
        QJsonArray arr_additionalDirectories;
        for (const auto &v : *data._additionalDirectories) arr_additionalDirectories.append(v);
        obj.insert("additionalDirectories", arr_additionalDirectories);
    }
    if (data._systemPrompt.has_value())
        obj.insert("systemPrompt", toJson(*data._systemPrompt));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<LogoutRequest> fromJson<LogoutRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for LogoutRequest");
    const QJsonObject obj = val.toObject();
    LogoutRequest result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const LogoutRequest &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<NewSessionRequest> fromJson<NewSessionRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for NewSessionRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("cwd"))
        return Utils::ResultError("Missing required field: cwd");
    if (!obj["cwd"].isString())
        return Utils::ResultError("Invalid type for field: cwd");
    if (!obj.contains("mcpServers"))
        return Utils::ResultError("Missing required field: mcpServers");
    if (!obj["mcpServers"].isArray())
        return Utils::ResultError("Invalid type for field: mcpServers");
    NewSessionRequest result;
    result._cwd = obj.value("cwd").toString();
    if (obj.contains("additionalDirectories") && obj["additionalDirectories"].isArray()) {
        const QJsonArray arr = obj["additionalDirectories"].toArray();
        QStringList list_additionalDirectories;
        for (const QJsonValue &v : arr) {
            list_additionalDirectories.append(v.toString());
        }
        result._additionalDirectories = list_additionalDirectories;
    }
    {
        const QJsonArray arr = obj["mcpServers"].toArray();
        for (const QJsonValue &v : arr) {
            const auto res0 = fromJson<McpServer>("mcpServers", v);
            if (!res0)
                return Utils::ResultError(res0.error());
            result._mcpServers.append(*res0);
        }
    }
    if (obj.contains("systemPrompt") && !obj["systemPrompt"].isNull()) {
        const auto res1 = fromJson<SystemPrompt>("systemPrompt", obj["systemPrompt"]);
        if (!res1)
            return Utils::ResultError(res1.error());
        result._systemPrompt = *res1;
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const NewSessionRequest &data)
{
    QJsonObject obj{{"cwd", data._cwd}};
    if (data._additionalDirectories.has_value()) {
        QJsonArray arr_additionalDirectories;
        for (const auto &v : *data._additionalDirectories) arr_additionalDirectories.append(v);
        obj.insert("additionalDirectories", arr_additionalDirectories);
    }
    QJsonArray arr_mcpServers;
    for (const auto &v : data._mcpServers) arr_mcpServers.append(toJsonValue(v));
    obj.insert("mcpServers", arr_mcpServers);
    if (data._systemPrompt.has_value())
        obj.insert("systemPrompt", toJson(*data._systemPrompt));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<PromptRequest> fromJson<PromptRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for PromptRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("prompt"))
        return Utils::ResultError("Missing required field: prompt");
    if (!obj["prompt"].isArray())
        return Utils::ResultError("Invalid type for field: prompt");
    PromptRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    {
        const QJsonArray arr = obj["prompt"].toArray();
        for (const QJsonValue &v : arr) {
            const auto res1 = fromJson<ContentBlock>("prompt", v);
            if (!res1)
                return Utils::ResultError(res1.error());
            result._prompt.append(*res1);
        }
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const PromptRequest &data)
{
    QJsonObject obj{{"sessionId", data._sessionId}};
    QJsonArray arr_prompt;
    for (const auto &v : data._prompt) arr_prompt.append(toJsonValue(v));
    obj.insert("prompt", arr_prompt);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ResumeSessionRequest> fromJson<ResumeSessionRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ResumeSessionRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("cwd"))
        return Utils::ResultError("Missing required field: cwd");
    if (!obj["cwd"].isString())
        return Utils::ResultError("Invalid type for field: cwd");
    ResumeSessionRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    result._cwd = obj.value("cwd").toString();
    if (obj.contains("additionalDirectories") && obj["additionalDirectories"].isArray()) {
        const QJsonArray arr = obj["additionalDirectories"].toArray();
        QStringList list_additionalDirectories;
        for (const QJsonValue &v : arr) {
            list_additionalDirectories.append(v.toString());
        }
        result._additionalDirectories = list_additionalDirectories;
    }
    if (obj.contains("mcpServers") && obj["mcpServers"].isArray()) {
        const QJsonArray arr = obj["mcpServers"].toArray();
        QList<McpServer> list_mcpServers;
        for (const QJsonValue &v : arr) {
            const auto res1 = fromJson<McpServer>("mcpServers", v);
            if (!res1)
                return Utils::ResultError(res1.error());
            list_mcpServers.append(*res1);
        }
        result._mcpServers = list_mcpServers;
    }
    if (obj.contains("systemPrompt") && !obj["systemPrompt"].isNull()) {
        const auto res2 = fromJson<SystemPrompt>("systemPrompt", obj["systemPrompt"]);
        if (!res2)
            return Utils::ResultError(res2.error());
        result._systemPrompt = *res2;
    }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ResumeSessionRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"cwd", data._cwd}
    };
    if (data._additionalDirectories.has_value()) {
        QJsonArray arr_additionalDirectories;
        for (const auto &v : *data._additionalDirectories) arr_additionalDirectories.append(v);
        obj.insert("additionalDirectories", arr_additionalDirectories);
    }
    if (data._mcpServers.has_value()) {
        QJsonArray arr_mcpServers;
        for (const auto &v : *data._mcpServers) arr_mcpServers.append(toJsonValue(v));
        obj.insert("mcpServers", arr_mcpServers);
    }
    if (data._systemPrompt.has_value())
        obj.insert("systemPrompt", toJson(*data._systemPrompt));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SetSessionConfigOptionRequest> fromJson<SetSessionConfigOptionRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SetSessionConfigOptionRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("configId"))
        return Utils::ResultError("Missing required field: configId");
    if (!obj["configId"].isString())
        return Utils::ResultError("Invalid type for field: configId");
    SetSessionConfigOptionRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    const auto res1 = fromJson<SessionConfigId>("configId", obj["configId"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._configId = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    {
        const QSet<QString> knownKeys{"sessionId", "configId", "_meta"};
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!knownKeys.contains(it.key()))
                result._additionalProperties.insert(it.key(), it.value());
        }
    }
    return result;
}

QJsonObject toJson(const SetSessionConfigOptionRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"configId", data._configId}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    for (auto it = data._additionalProperties.constBegin(); it != data._additionalProperties.constEnd(); ++it)
        obj.insert(it.key(), it.value());
    return obj;
}

template<>
Utils::Result<SetSessionModeRequest> fromJson<SetSessionModeRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SetSessionModeRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    if (!obj.contains("modeId"))
        return Utils::ResultError("Missing required field: modeId");
    if (!obj["modeId"].isString())
        return Utils::ResultError("Invalid type for field: modeId");
    SetSessionModeRequest result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    const auto res1 = fromJson<SessionModeId>("modeId", obj["modeId"]);
    if (!res1)
        return Utils::ResultError(res1.error());
    result._modeId = *res1;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SetSessionModeRequest &data)
{
    QJsonObject obj{
        {"sessionId", data._sessionId},
        {"modeId", data._modeId}
    };
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ClientRequest> fromJson<ClientRequest>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ClientRequest");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("id"))
        return Utils::ResultError("Missing required field: id");
    if (!obj.contains("method"))
        return Utils::ResultError("Missing required field: method");
    if (!obj["method"].isString())
        return Utils::ResultError("Invalid type for field: method");
    ClientRequest result;
    const auto res0 = fromJson<RequestId>("id", obj["id"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._id = *res0;
    result._method = obj.value("method").toString();
    if (obj.contains("params"))
        result._params = obj.value("params").toString();
    return result;
}

QJsonObject toJson(const ClientRequest &data)
{
    QJsonObject obj{
        {"id", toJsonValue(data._id)},
        {"method", data._method}
    };
    if (data._params.has_value())
        obj.insert("params", *data._params);
    return obj;
}

template<>
Utils::Result<ElicitationContentValue> fromJson<ElicitationContentValue>(const QJsonValue &val)
{
    if (val.isString())
        return ElicitationContentValue(val.toString());
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (d == std::trunc(d)
                && d >= double(std::numeric_limits<int>::min())
                && d <= double(std::numeric_limits<int>::max())) {
            return ElicitationContentValue(static_cast<int>(d));
        }
    }
    if (val.isDouble())
        return ElicitationContentValue(val.toDouble());
    if (val.isBool())
        return ElicitationContentValue(val.toBool());
    if (val.isArray()) {
        QList<QString> list;
        for (const auto &elem : val.toArray())
            list.append(elem.toString());
        return ElicitationContentValue(std::move(list));
    }
    return Utils::ResultError("Invalid ElicitationContentValue");
}

QJsonValue toJsonValue(const ElicitationContentValue &val)
{
    return std::visit([](const auto &v) -> QJsonValue {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, QList<QString>>) {
            QJsonArray arr;
            for (const auto &elem : v)
                arr.append(elem);
            return arr;
        } else
        {
            return QVariant::fromValue(v).toJsonValue();
        }
    }, val);
}

template<>
Utils::Result<ElicitationAcceptAction> fromJson<ElicitationAcceptAction>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ElicitationAcceptAction");
    const QJsonObject obj = val.toObject();
    ElicitationAcceptAction result;
    if (obj.contains("content"))
        if (!obj["content"].isNull()) {
            result._content = obj.value("content").toObject();
        }
    return result;
}

QJsonObject toJson(const ElicitationAcceptAction &data)
{
    QJsonObject obj;
    if (data._content.has_value())
        obj.insert("content", *data._content);
    return obj;
}

template<>
Utils::Result<CreateElicitationResponse> fromJson<CreateElicitationResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CreateElicitationResponse");
    const QJsonObject obj = val.toObject();
    CreateElicitationResponse result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    {
        const QSet<QString> knownKeys{"_meta"};
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!knownKeys.contains(it.key()))
                result._additionalProperties.insert(it.key(), it.value());
        }
    }
    return result;
}

QJsonObject toJson(const CreateElicitationResponse &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    for (auto it = data._additionalProperties.constBegin(); it != data._additionalProperties.constEnd(); ++it)
        obj.insert(it.key(), it.value());
    return obj;
}

template<>
Utils::Result<CreateTerminalResponse> fromJson<CreateTerminalResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CreateTerminalResponse");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("terminalId"))
        return Utils::ResultError("Missing required field: terminalId");
    if (!obj["terminalId"].isString())
        return Utils::ResultError("Invalid type for field: terminalId");
    CreateTerminalResponse result;
    const auto res0 = fromJson<TerminalId>("terminalId", obj["terminalId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._terminalId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const CreateTerminalResponse &data)
{
    QJsonObject obj{{"terminalId", data._terminalId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<KillTerminalResponse> fromJson<KillTerminalResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for KillTerminalResponse");
    const QJsonObject obj = val.toObject();
    KillTerminalResponse result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const KillTerminalResponse &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ReadTextFileResponse> fromJson<ReadTextFileResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ReadTextFileResponse");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("content"))
        return Utils::ResultError("Missing required field: content");
    if (!obj["content"].isString())
        return Utils::ResultError("Invalid type for field: content");
    ReadTextFileResponse result;
    result._content = obj.value("content").toString();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ReadTextFileResponse &data)
{
    QJsonObject obj{{"content", data._content}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ReleaseTerminalResponse> fromJson<ReleaseTerminalResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ReleaseTerminalResponse");
    const QJsonObject obj = val.toObject();
    ReleaseTerminalResponse result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const ReleaseTerminalResponse &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<SelectedPermissionOutcome> fromJson<SelectedPermissionOutcome>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for SelectedPermissionOutcome");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("optionId"))
        return Utils::ResultError("Missing required field: optionId");
    if (!obj["optionId"].isString())
        return Utils::ResultError("Invalid type for field: optionId");
    SelectedPermissionOutcome result;
    const auto res0 = fromJson<PermissionOptionId>("optionId", obj["optionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._optionId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const SelectedPermissionOutcome &data)
{
    QJsonObject obj{{"optionId", data._optionId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<RequestPermissionOutcome> fromJson<RequestPermissionOutcome>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Invalid RequestPermissionOutcome: expected object");
    const QJsonObject obj = val.toObject();
    const QString kind = obj.value("outcome").toString();
    RequestPermissionOutcome result;
    result._kind = kind;
    if (kind == "cancelled")
        result._value = std::monostate{};
    else if (kind == "selected") {
        const auto res0 = fromJson<SelectedPermissionOutcome>(val);
        if (!res0)
            return Utils::ResultError(res0.error());
        result._value = *res0;
    }
    else
        return Utils::ResultError("Invalid RequestPermissionOutcome: unknown outcome \"" + kind + "\"");
    return result;
}

QJsonObject toJson(const RequestPermissionOutcome &data)
{
    QJsonObject obj = std::visit([](const auto &v) -> QJsonObject {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::monostate>) return {};
        else return toJson(v);
    }, data._value);
    obj.insert("outcome", data._kind);
    return obj;
}

QJsonValue toJsonValue(const RequestPermissionOutcome &val)
{
    return toJson(val);
}

template<>
Utils::Result<RequestPermissionResponse> fromJson<RequestPermissionResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for RequestPermissionResponse");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("outcome"))
        return Utils::ResultError("Missing required field: outcome");
    RequestPermissionResponse result;
    const auto res0 = fromJson<RequestPermissionOutcome>("outcome", obj["outcome"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._outcome = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const RequestPermissionResponse &data)
{
    QJsonObject obj{{"outcome", toJsonValue(data._outcome)}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<TerminalExitStatus> fromJson<TerminalExitStatus>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for TerminalExitStatus");
    const QJsonObject obj = val.toObject();
    TerminalExitStatus result;
    if (obj.contains("exitCode"))
        if (!obj["exitCode"].isNull()) {
            result._exitCode = obj.value("exitCode").toInt();
        }
    if (obj.contains("signal"))
        if (!obj["signal"].isNull()) {
            result._signal = obj.value("signal").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const TerminalExitStatus &data)
{
    QJsonObject obj;
    if (data._exitCode.has_value())
        obj.insert("exitCode", *data._exitCode);
    if (data._signal.has_value())
        obj.insert("signal", *data._signal);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<TerminalOutputResponse> fromJson<TerminalOutputResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for TerminalOutputResponse");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("output"))
        return Utils::ResultError("Missing required field: output");
    if (!obj["output"].isString())
        return Utils::ResultError("Invalid type for field: output");
    if (!obj.contains("truncated"))
        return Utils::ResultError("Missing required field: truncated");
    if (!obj["truncated"].isBool())
        return Utils::ResultError("Invalid type for field: truncated");
    TerminalOutputResponse result;
    result._output = obj.value("output").toString();
    result._truncated = obj.value("truncated").toBool();
    // "exitStatus": a parse failure leaves the field at its default.
    (void) [&]() -> Utils::Result<> {
        if (obj.contains("exitStatus") && !obj["exitStatus"].isNull()) {
            const auto exitStatusRes0 = fromJson<TerminalExitStatus>("exitStatus", obj["exitStatus"]);
            if (!exitStatusRes0)
                return Utils::ResultError(exitStatusRes0.error());
            result._exitStatus = *exitStatusRes0;
        }
        return {};
    }();
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const TerminalOutputResponse &data)
{
    QJsonObject obj{
        {"output", data._output},
        {"truncated", data._truncated}
    };
    if (data._exitStatus.has_value())
        obj.insert("exitStatus", toJson(*data._exitStatus));
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<WaitForTerminalExitResponse> fromJson<WaitForTerminalExitResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for WaitForTerminalExitResponse");
    const QJsonObject obj = val.toObject();
    WaitForTerminalExitResponse result;
    if (obj.contains("exitCode"))
        if (!obj["exitCode"].isNull()) {
            result._exitCode = obj.value("exitCode").toInt();
        }
    if (obj.contains("signal"))
        if (!obj["signal"].isNull()) {
            result._signal = obj.value("signal").toString();
        }
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const WaitForTerminalExitResponse &data)
{
    QJsonObject obj;
    if (data._exitCode.has_value())
        obj.insert("exitCode", *data._exitCode);
    if (data._signal.has_value())
        obj.insert("signal", *data._signal);
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<WriteTextFileResponse> fromJson<WriteTextFileResponse>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for WriteTextFileResponse");
    const QJsonObject obj = val.toObject();
    WriteTextFileResponse result;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const WriteTextFileResponse &data)
{
    QJsonObject obj;
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<CancelNotification> fromJson<CancelNotification>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CancelNotification");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("sessionId"))
        return Utils::ResultError("Missing required field: sessionId");
    if (!obj["sessionId"].isString())
        return Utils::ResultError("Invalid type for field: sessionId");
    CancelNotification result;
    const auto res0 = fromJson<SessionId>("sessionId", obj["sessionId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._sessionId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const CancelNotification &data)
{
    QJsonObject obj{{"sessionId", data._sessionId}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

template<>
Utils::Result<ClientNotification> fromJson<ClientNotification>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for ClientNotification");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("method"))
        return Utils::ResultError("Missing required field: method");
    if (!obj["method"].isString())
        return Utils::ResultError("Invalid type for field: method");
    ClientNotification result;
    result._method = obj.value("method").toString();
    if (obj.contains("params"))
        result._params = obj.value("params").toString();
    return result;
}

QJsonObject toJson(const ClientNotification &data)
{
    QJsonObject obj{{"method", data._method}};
    if (data._params.has_value())
        obj.insert("params", *data._params);
    return obj;
}

template<>
Utils::Result<CancelRequestNotification> fromJson<CancelRequestNotification>(const QJsonValue &val)
{
    if (!val.isObject())
        return Utils::ResultError("Expected JSON object for CancelRequestNotification");
    const QJsonObject obj = val.toObject();
    if (!obj.contains("requestId"))
        return Utils::ResultError("Missing required field: requestId");
    CancelRequestNotification result;
    const auto res0 = fromJson<RequestId>("requestId", obj["requestId"]);
    if (!res0)
        return Utils::ResultError(res0.error());
    result._requestId = *res0;
    if (obj.contains("_meta"))
        if (!obj["_meta"].isNull()) {
            result.__meta = obj.value("_meta").toObject();
        }
    return result;
}

QJsonObject toJson(const CancelRequestNotification &data)
{
    QJsonObject obj{{"requestId", toJsonValue(data._requestId)}};
    if (data.__meta.has_value())
        obj.insert("_meta", *data.__meta);
    return obj;
}

} // namespace Acp
