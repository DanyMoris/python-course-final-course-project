#pragma once

#include <boost/log/attributes.hpp>
#include <boost/log/utility/setup/common_attributes.hpp>
#include <boost/log/utility/setup/console.hpp>
#include <boost/log/trivial.hpp>
#include <boost/log/utility/manipulators/add_value.hpp>
#include <string_view>
#include "json_loader.h"

namespace server_logging
{
    namespace json = boost::json;
    namespace logging = boost::log;
    namespace keywords = boost::log::keywords;
    namespace expr = boost::log::expressions;

    BOOST_LOG_ATTRIBUTE_KEYWORD(additional_data, "AdditionalData", json::value);

    void InitLogger();
    void LogServerStarted(std::string_view address, unsigned short port);
    void LogServerExited(int code, std::string_view exception_msg = {});
    void LogRequestReceived(std::string_view ip, std::string_view uri, std::string_view method);
    void LogResponseSent(std::string_view ip, long long response_time_ms, int code,
        std::string_view content_type, bool has_content_type);
    void LogNetworkError(int code, std::string_view text, std::string_view where);
}
