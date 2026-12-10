import copy

import uvicorn


def add_client_address_argument(parser):
    parser.add_argument(
        "--show-client-address",
        dest="hide_client_address",
        action="store_false",
        help="Show client IP addresses and ports in access logs"
    )


def create_log_config(hide_client_address=True, timestamps=False):
    log_config = copy.deepcopy(uvicorn.config.LOGGING_CONFIG)
    if hide_client_address:
        log_config["formatters"]["access"]["fmt"] = (
            '%(levelprefix)s "%(request_line)s" %(status_code)s'
        )
    if timestamps:
        for formatter in log_config["formatters"].values():
            formatter["fmt"] = "%(asctime)s " + formatter["fmt"]
    return log_config
