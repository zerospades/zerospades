/*
 Copyright (c) 2013 yvt, learn_more

 This file is part of OpenSpades.

 OpenSpades is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 OpenSpades is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with OpenSpades.  If not, see <http://www.gnu.org/licenses/>.

 */

#include <enet/enet.h>
#include <regex>

#include "ServerAddress.h"
#include <Core/Strings.h>

namespace spades {

	// unsigned long version of atol, cross-platform (including MSVC)
	uint32_t ServerAddress::ParseIntegerAddress(const std::string& str) {
		uint32_t vl = 0;
		for (size_t i = 0; i < str.size(); i++) {
			char c = str[i];
			if (c >= '0' && c <= '9') {
				vl *= 10;
				vl += (uint32_t)(c - '0');
			} else {
				break;
			}
		}

		return vl;
	}

	namespace {
		// The version an address may end with: `:0.75` or `:.75`, with its dot,
		// as a bare `:75` is a port.
		std::regex const v075regex{"(.*):0?\\.75"};
		std::regex const v076regex{"(.*):0?\\.76"};
	} // namespace

	ServerAddress::ServerAddress(std::string address, ProtocolVersion version)
	    : mAddress(address), mVersion(version) {
		std::smatch matchResult;

		if (std::regex_match(address, matchResult, v075regex)) {
			mVersion = ProtocolVersion::v075;
			mAddress = matchResult[1];
		} else if (std::regex_match(address, matchResult, v076regex)) {
			mVersion = ProtocolVersion::v076;
			mAddress = matchResult[1];
		}
	}

	std::string ServerAddress::StripProtocol(const std::string& address) {
		if (address.find("aos:///") == 0)
			return address.substr(7);
		else if (address.find("aos://") == 0)
			return address.substr(6);
		return address;
	}

	bool ServerAddress::Resolve(ENetAddress& addr) const {
		std::string address = StripProtocol(mAddress);

		// Nothing is left as it was found: an address that does not resolve
		// is no address (ENET_HOST_ANY), not whatever was there.
		addr = ENetAddress();
		size_t pos = address.find(':');
		if (pos == std::string::npos) {
			addr.port = 32887;
		} else {
			addr.port = atoi(address.substr(pos + 1).c_str());
			address = address.substr(0, pos);
		}

		// A number is the address itself, as Ace of Spades writes one; anything
		// else is a name or a dotted address to look up.
		const bool isNumber =
		  !address.empty() && address.find_first_not_of("0123456789") == std::string::npos;
		if (isNumber) {
			addr.host = ParseIntegerAddress(address);
			return true;
		}
		if (address.empty() || enet_address_set_host(&addr, address.c_str()) != 0) {
			addr.host = ENET_HOST_ANY;
			return false;
		}
		return true;
	}

	ENetAddress ServerAddress::GetENetAddress() const {
		ENetAddress addr;
		Resolve(addr);
		return addr;
	}

	std::string ServerAddress::ToString(bool includeProtocol) const {
		if (!includeProtocol)
			return StripProtocol(mAddress);
		return mAddress;
	}

	std::string ServerAddress::GetIPString() const {
		ENetAddress addr = GetENetAddress();
		char buf[64];
		if (enet_address_get_host_ip(&addr, buf, sizeof(buf)) == 0)
			return buf;
		return StripProtocol(mAddress);
	}
	
	std::string ServerAddress::GetDisplayName() const {
		std::string address = StripProtocol(mAddress);

		size_t pos = address.find(':');
		if (pos != std::string::npos)
			address = address.substr(0, pos);

		if (address == "16777343" || address.compare(0, 4, "127.") == 0)
			address = _Tr("ServerAddress", "Localhost");

		return address;
	}

}; // namespace spades