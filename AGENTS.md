# Compatibility requirement

Keep the common macOS and Windows codebase compatible across Cubase updates.
Do not introduce a global allowlist of Cubase versions, build numbers, PE timestamps,
image sizes or UUIDs. Build identity is diagnostic information, not a feature gate.

Resolve dependencies individually at runtime: query interfaces, identify native
methods and fields by validated code/layout evidence, and cache the result. A missing
or ambiguous dependency must disable only the operations that need it. Never call
unvalidated native addresses or assume an object layout to bypass a version check.

Test unknown build identities, moved methods and missing/ambiguous dependencies.
Known-build live tests are evidence of testing, not the list of allowed hosts.
Do not describe the Windows migration as complete while native address/layout
tables still require an exact reference image.
