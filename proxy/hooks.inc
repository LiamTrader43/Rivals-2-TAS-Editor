// The SnapNet functions the tool hooks: each TAS_HOOK(name) has a
// Hook_<name> in proxy.cpp, and inject_main.cpp points the game's import
// slot for that function at it.

// Online block: online matches connect through here (DTLS); local matches
// use snapnet_client_connect_loopback instead.
TAS_HOOK(snapnet_client_connect)

// Logging.
TAS_HOOK(snapnet_client_connect_loopback)
TAS_HOOK(snapnet_transport_dtls_create)
TAS_HOOK(snapnet_registry_register_entity)
TAS_HOOK(snapnet_server_create)
TAS_HOOK(snapnet_client_create)
TAS_HOOK(snapnet_client_run_simulation)

// Frame control: pause and frame advance.
TAS_HOOK(snapnet_server_run)
TAS_HOOK(snapnet_client_run_input)

// Inputs: recording, playback and the overlay's rewrite.
TAS_HOOK(snapnet_simulation_get_input)

// The game's own save-state / pause-menu messages, so the tool can send
// them in versus.
TAS_HOOK(snapnet_registry_register_reliable_message)
TAS_HOOK(snapnet_client_send_reliable_message)

// Save states: spots the game's SaveState (its first SnapNet call) to find
// the save-state registry and slot, and LoadState (to reset the match frame
// counter when a state loads).
TAS_HOOK(snapnet_bitwriter_create)
TAS_HOOK(snapnet_bitreader_create)
