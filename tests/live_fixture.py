# SPDX-License-Identifier: Apache-2.0
"""Failure boundary for live scenarios that deliberately share a scratch project."""

class ScenarioFailed(RuntimeError):
    pass


class GroupFixture:
    def __init__(self, resources, remove, stop, failure_count):
        self.resources, self.remove, self.stop = resources, remove, stop
        self.failure_count = failure_count

    def run(self, name, action):
        before = self.failure_count()
        owned_from = len(self.resources)
        error = None
        try:
            action()
        except Exception as exc:
            error = exc
        if error is None and self.failure_count() == before:
            return
        cleanup_errors = []
        try:
            self.stop()
        except Exception as exc:
            cleanup_errors.append(str(exc))
        for resource in reversed(self.resources[owned_from:]):
            if not resource:
                continue
            try:
                self.remove(resource)
                self.resources.remove(resource)
            except Exception as exc:
                cleanup_errors.append(str(exc))
        # Undo cannot prove restoration of plug-in state, markers and the mixer.
        # Never run later scenarios against an uncertain shared project.
        message = f"{name}: {error or 'assertion failed'}; dependent scenarios stopped"
        if cleanup_errors:
            message += "; cleanup: " + "; ".join(cleanup_errors)
        raise ScenarioFailed(message) from error
