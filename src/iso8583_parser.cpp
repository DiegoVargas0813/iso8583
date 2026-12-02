#include "iso8583_parser.hpp"
#include <algorithm>
#include <utility>

namespace payment_gateway {

Iso8583Parser::Iso8583Parser(FieldTable fields)
    : fields_(std::move(fields)) {}

Iso8583Parser::FieldTable Iso8583Parser::nibss_fields() {
    // Initialize all fields as unused.
    FieldTable table{};

    // Primary bitmap Data Elements.
    table[2]  = {FieldFormat::llvar, 19};   // PAN
    table[3]  = {FieldFormat::fixed, 6};    // Processing Code
    table[4]  = {FieldFormat::fixed, 12};   // Transaction Amount
    table[7]  = {FieldFormat::fixed, 10};   // Transmission Date and Time
    table[11] = {FieldFormat::fixed, 6};    // STAN
    table[12] = {FieldFormat::fixed, 6};    // Local Transaction Time
    table[13] = {FieldFormat::fixed, 4};    // Local Transaction Date
    table[14] = {FieldFormat::fixed, 4};    // Expiration Date
    table[18] = {FieldFormat::fixed, 4};    // Merchant Type
    table[22] = {FieldFormat::fixed, 3};    // POS Entry Mode
    table[25] = {FieldFormat::fixed, 2};    // POS Condition Code
    table[32] = {FieldFormat::llvar, 11};   // Acquiring Institution ID
    table[35] = {FieldFormat::llvar, 37};   // Track 2 Data
    table[37] = {FieldFormat::fixed, 12};   // RRN
    table[39] = {FieldFormat::fixed, 2};    // Response Code
    table[41] = {FieldFormat::fixed, 8};    // Terminal ID
    table[42] = {FieldFormat::fixed, 15};   // Card Acceptor ID
    table[49] = {FieldFormat::fixed, 3};    // Transaction Currency
    table[55] = {FieldFormat::lllvar, 510}; // ICC / EMV Data

    // Secondary bitmap Data Elements.
    table[123] = {FieldFormat::lllvar, 15}; // POS Data Code

    return table;
}

std::string Iso8583Parser::parse_fixed( const std::string& wire, std::size_t& offset, std::size_t length) {
    // Validate the cursor and remaining bytes.
    // Use subtraction to avoid unsigned integer overflow.

    // The if protects against out of bound reads, unsigned inter overflows and truncated fields.
    if (offset > wire.size() || length > wire.size() - offset) {
        throw ParseError("Truncated fixed field");
    }

    // Extract exactly the requested number of bytes.
    std::string value = wire.substr(offset, length);

    // Advance the cursor to the next unread byte.
    offset += length;

    return value;
}

std::string Iso8583Parser::parse_llvar(const std::string& wire, std::size_t& offset, std::size_t maximum) {
    // Extract the two-byte length prefix.
    std::string prefix = parse_fixed(wire, offset, 2);

    // Validate that every prefix character is a decimal digit.
    if (!std::all_of(prefix.begin(), prefix.end(),
        [](char c) {
            return c >= '0' && c <= '9';
        })) {
        throw ParseError("Invalid LLVAR length prefix");
    }

    // Convert the validated prefix into a numeric length.
    std::size_t length = std::stoul(prefix);

    // Enforce the maximum defined by the field specification.
    if (length > maximum) {
        throw ParseError("LLVAR length exceeds maximum");
    }

    // Safely extract the value and advance the cursor.
    return parse_fixed(wire, offset, length);
}

std::string Iso8583Parser::parse_lllvar(
    const std::string& wire,
    std::size_t& offset,
    std::size_t maximum
) {
    // Extract the three-byte length prefix.
    std::string prefix = parse_fixed(wire, offset, 3);

    // Validate that every prefix character is a decimal digit.
    if (!std::all_of(prefix.begin(), prefix.end(),
        [](char c) {
            return c >= '0' && c <= '9';
        })) {
        throw ParseError("Invalid LLLVAR length prefix");
    }

    // Convert the validated prefix into a numeric length.
    std::size_t length = std::stoul(prefix);

    // Enforce the maximum defined by the field specification.
    if (length > maximum) {
        throw ParseError("LLLVAR length exceeds maximum");
    }

    // Safely extract the value and advance the cursor.
    return parse_fixed(wire, offset, length);
}

Iso8583Parser::PresenceMap Iso8583Parser::parse_bitmaps(
    const std::string& wire,
    std::size_t& offset
) {
    // Initialize all Data Elements as absent.
    PresenceMap present{};

    // Convert a hexadecimal character into its numeric value.
    auto hex_to_int = [](char c) -> int {
        if (c >= '0' && c <= '9')
            return c - '0';

        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;

        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;

        throw ParseError("Invalid hexadecimal bitmap character");
    };

    // Decode a bitmap starting at the specified DE number.
    auto decode_bitmap = [&](const std::string& bitmap,
                             std::size_t first_de) {
        for (std::size_t i = 0; i < bitmap.size(); ++i) {
            int value = hex_to_int(bitmap[i]);

            // Read the four bits from MSB to LSB.
            for (std::size_t bit = 0; bit < 4; ++bit) {
                std::size_t de = first_de + i * 4 + bit;

                present[de] = (value & (8 >> bit)) != 0;
            }
        }
    };

    // Extract and decode the primary bitmap (DE1-DE64).
    std::string primary = parse_fixed(wire, offset, 16);
    decode_bitmap(primary, 1);

    // Bit 1 indicates whether a secondary bitmap exists.
    bool has_secondary = present[1];

    // DE1 is an indicator, not an ordinary Data Element.
    present[1] = false;

    // Extract and decode the secondary bitmap (DE65-DE128).
    if (has_secondary) {
        std::string secondary = parse_fixed(wire, offset, 16);
        decode_bitmap(secondary, 65);
    }

    return present;
}

ParsedMessage Iso8583Parser::parse(
    const std::string& payload
) const {
    // Initialize the result and cursor.
    ParsedMessage message{};
    std::size_t offset = 0;

    // Extract the 4-byte MTI.
    message.mti = parse_fixed(payload, offset, 4);

    // Decode the primary and optional secondary bitmap.
    message.present = parse_bitmaps(payload, offset);

    // Traverse all possible Data Elements in ascending order.
    for (std::size_t de = 2; de < message.present.size(); ++de) {

        // Skip fields that are not present.
        if (!message.present[de]) {
            continue;
        }

        // Retrieve the field specification.
        const FieldSpec& spec = fields_[de];

        // Select the appropriate extraction function.
        switch (spec.format) {
            case FieldFormat::fixed:
                message.fields[de] =
                    parse_fixed(payload, offset, spec.maximum);
                break;

            case FieldFormat::llvar:
                message.fields[de] =
                    parse_llvar(payload, offset, spec.maximum);
                break;

            case FieldFormat::lllvar:
                message.fields[de] =
                    parse_lllvar(payload, offset, spec.maximum);
                break;

            case FieldFormat::unused:
            default:
                throw ParseError(
                    "Unsupported Data Element: DE" +
                    std::to_string(de)
                );
        }
    }

    // Reject unexpected bytes after the last field.
    if (offset != payload.size()) {
        throw ParseError("Unexpected trailing bytes");
    }

    // Return the result only after successful parsing.
    return message;
}

} // namespace payment_gateway
