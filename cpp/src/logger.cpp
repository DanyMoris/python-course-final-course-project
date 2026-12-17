#include "logger.h"

#include <boost/date_time/posix_time/posix_time.hpp>
#include <iostream>

namespace server_logging
{
    namespace
    {
        const char* ToString(boost::log::trivial::severity_level severity)
        {
            switch (severity)
            {
                case boost::log::trivial::trace: return "trace";
                case boost::log::trivial::debug: return "debug";
                case boost::log::trivial::info: return "info";
                case boost::log::trivial::warning: return "warning";
                case boost::log::trivial::error: return "error";
                case boost::log::trivial::fatal: return "fatal";
            }
            return "unknown";
        }
    }

    void InitLogger()
    {
        logging::add_common_attributes();

        logging::add_console_log(
            std::cout,
            keywords::auto_flush = true,
            keywords::format =[](const logging::record_view& rec, logging::formatting_ostream& strm)
            {
                json::object root;

                auto ts = logging::extract<boost::posix_time::ptime>("TimeStamp", rec);
                if (ts)
                {
                    root["timestamp"] = boost::posix_time::to_iso_extended_string(*ts);
                } else
                {
                    root["timestamp"] = "";
                }

                auto severity = logging::extract<logging::trivial::severity_level>("Severity", rec);
                root["severity"] = severity ? ToString(*severity) : "unknown";

                if (auto data = rec[additional_data])
                {
                    root["data"] = *data;
                } else
                {
                    root["data"] = json::object{};
                }

                root["message"] = rec[expr::smessage].get();
                strm << json::serialize(root);
            });
    }

    void LogServerStarted(std::string_view address, unsigned short port)
    {
        json::value data {
            {"port", port},
            {"address", std::string(address)}
        };
        BOOST_LOG_TRIVIAL(info) << logging::add_value(additional_data, data) << "server started";
    }

    void LogServerExited(int code, std::string_view exception_msg)
    {
        json::object data;
        data["code"] = code;
        if (!exception_msg.empty())
        {
            data["exception"] = std::string(exception_msg);
        }
        BOOST_LOG_TRIVIAL(info) << logging::add_value(additional_data, json::value(std::move(data))) << "server excited";
    }

    void LogRequestReceived(std::string_view ip, std::string_view uri, std::string_view method)
    {
        json::value data{
            {"ip", std::string(ip)},
            {"URI", std::string(uri)},
            {"method", std::string(method)}
        };
        BOOST_LOG_TRIVIAL(info) << logging::add_value(additional_data, data) << "request received";
    }

    void LogResponseSent(std::string_view ip, long long response_time_ms, int code,
        std::string_view content_type, bool has_content_type)
    {
        json::object data;
        data["ip"] = std::string(ip);
        data["response_time"] = response_time_ms;
        data["code"] = code;
        if (has_content_type)
        {
            data["content_type"] = std::string(content_type);
        } else
        {
            data["content_type"] = nullptr;
        }

        BOOST_LOG_TRIVIAL(info) << logging::add_value(additional_data, json::value(std::move(data))) << "response sent";
    }

    void LogNetworkError(int code, std::string_view text, std::string_view where)
    {
        json::value data{
            {"code", code},
            {"text", std::string(text)},
            {"where", std::string(where)}
        };
        BOOST_LOG_TRIVIAL(error) << logging::add_value(additional_data, data) << "error";
    }
}