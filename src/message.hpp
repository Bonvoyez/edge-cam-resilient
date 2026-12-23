// The JSON sent over MQTT. Both ends are ours, so only this exact layout is accepted.
#pragma once

#include "store.hpp"

#include <optional>
#include <string>
#include <vector>

// Device ids appear in topics and JSON, so only letters, digits, '-' and '_' are allowed.
bool valid_device_id(const std::string& id);

std::string to_json(const StoredEvent& event);
std::optional<StoredEvent> from_json(const std::string& json);

// Several events in one message, one JSON object per line.
std::string to_batch(const std::vector<StoredEvent>& events);
// Empty if the message is empty or any line is malformed: a batch is taken whole or not at all.
std::optional<std::vector<StoredEvent>> from_batch(const std::string& batch);
